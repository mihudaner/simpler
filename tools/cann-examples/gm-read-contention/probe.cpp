// Copyright (c) PyPTO Contributors. See LICENSE in the repository root.
#include <cstdint>

constexpr uint32_t kBlocks = 32, kWorkers = 96, kRounds = 41;
constexpr uint32_t kLineWords = 64 / sizeof(uint64_t);

struct alignas(64) Sample {
    uint64_t begin, end, sum;
    uint32_t slot, core;
};

#if defined(PROBE_DEVICE)
#include <pto/pto-inst.hpp>

template <bool Bypass>
AICORE inline void
measure(__gm__ uint64_t *words, __gm__ Sample *samples, uint32_t readers, uint32_t count, uint32_t private_lines) {
    const uint32_t block = get_block_idx();
#ifdef __DAV_VEC__
    const uint32_t lane = 1 + get_subblockid();
#else
    constexpr uint32_t lane = 0;
#endif
    const uint32_t slot = 3 * block + lane;
    // Interleave the two halves of the logical block range as the population grows.
    const uint32_t rank = 3 * (2 * (block % 16) + block / 16) + lane;
    const bool active = rank < readers;
    auto *word = words + (private_lines ? slot * kLineWords : 0);
    const uint32_t core = get_coreid();
    for (uint32_t r = 0; r < kRounds; ++r) {
        pto::SYNCALL<pto::SyncCoreType::Mix>();
        uint64_t begin = 0, end = 0, sum = 0;
        if (active) {
            asm volatile("MOV %0, SYS_CNT" : "=l"(begin) : : "memory");
#pragma clang loop unroll(disable)
            for (uint32_t i = 0; i < count; ++i) {
                uint64_t value;
                if constexpr (Bypass) value = __builtin_cce_ld_dev(word, 0);
                else asm volatile("LD_IO.b64 %0, [%1], #0, #0" : "=l"(value) : "l"(word) : "memory");
                sum += value;
            }
            asm volatile("MOV %0, %0\n\tMOV %1, SYS_CNT" : "+l"(sum), "=&l"(end) : : "memory");
        }
        pto::SYNCALL<pto::SyncCoreType::Mix>();
        auto *out = samples + r * kWorkers + slot;
        out->begin = begin;
        out->end = end;
        out->sum = sum;
        out->slot = slot;
        out->core = core;
        dcci(out, SINGLE_CACHE_LINE, CACHELINE_OUT);
        dsb(DSB_DDR);
    }
}

extern "C" __global__ AICORE void read_case(
    __gm__ uint64_t *words, __gm__ Sample *samples, uint32_t readers, uint32_t count, uint32_t private_lines,
    uint32_t bypass
) {
    if (bypass) measure<true>(words, samples, readers, count, private_lines);
    else measure<false>(words, samples, readers, count, private_lines);
}

extern "C" void launch_read_case(
    void *words, void *samples, uint32_t readers, uint32_t count, uint32_t private_lines, uint32_t bypass, void *stream
) {
    read_case<<<kBlocks, nullptr, stream>>>(
        static_cast<uint64_t *>(words), static_cast<Sample *>(samples), readers, count, private_lines, bypass
    );
}
#else
#include <acl/acl.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" void launch_read_case(void *, void *, uint32_t, uint32_t, uint32_t, uint32_t, void *);
static void check(int rc, const char *call) {
    if (rc) throw std::runtime_error(std::string(call) + " rc=" + std::to_string(rc));
}

int main(int argc, char **argv) {
    if (argc != 6 || !std::getenv("TASK_DEVICE")) {
        std::fprintf(
            stderr, "usage (in allocation): probe 16|32|48|96 1|5|10|20|50|100 io|dev shared|private NEW.csv\n"
        );
        return 2;
    }
    try {
        const int device = std::stoi(std::getenv("TASK_DEVICE"));
        const uint32_t readers = std::stoul(argv[1]), count = std::stoul(argv[2]);
        const std::string op = argv[3], layout = argv[4];
        if (!std::set<uint32_t>{16, 32, 48, 96}.count(readers) ||
            !std::set<uint32_t>{1, 5, 10, 20, 50, 100}.count(count) || (op != "io" && op != "dev") ||
            (layout != "shared" && layout != "private") || std::filesystem::exists(argv[5]))
            throw std::runtime_error("invalid case or output exists");
        check(aclInit(nullptr), "aclInit");
        check(aclrtSetDevice(device), "aclrtSetDevice");
        int64_t cubes = 0, vecs = 0;
        check(aclrtGetDeviceInfo(device, ACL_DEV_ATTR_CUBE_CORE_NUM, &cubes), "cube count");
        check(aclrtGetDeviceInfo(device, ACL_DEV_ATTR_VECTOR_CORE_NUM, &vecs), "vector count");
        const char *soc = aclrtGetSocName();
        if (!soc || std::string(soc).find("Ascend950") != 0 || cubes < 32 || vecs < 64)
            throw std::runtime_error("requires 32C+64V on Ascend950");
        std::fprintf(
            stderr, "soc=%s device=%d readers=%u loads=%u op=%s layout=%s\n", soc, device, readers, count, op.c_str(),
            layout.c_str()
        );
        aclrtStream stream;
        check(aclrtCreateStream(&stream), "stream");
        std::array<uint64_t, kLineWords * kWorkers> values{};
        for (unsigned s = 0; s < kWorkers; ++s)
            values[s * kLineWords] = 17 + s;
        std::vector<Sample> host(kRounds * kWorkers);
        size_t bytes = host.size() * sizeof(Sample);
        void *words, *samples;
        check(aclrtMalloc(&words, sizeof(values), ACL_MEM_MALLOC_HUGE_FIRST), "words");
        check(aclrtMalloc(&samples, bytes, ACL_MEM_MALLOC_HUGE_FIRST), "samples");
        check(aclrtMemcpy(words, sizeof(values), values.data(), sizeof(values), ACL_MEMCPY_HOST_TO_DEVICE), "input");
        check(aclrtMemset(samples, bytes, 0xff, bytes), "poison samples");
        bool separate = layout == "private";
        launch_read_case(words, samples, readers, count, separate, op == "dev", stream);
        check(aclrtSynchronizeStreamWithTimeout(stream, 15000), "sync");
        check(aclrtMemcpy(host.data(), bytes, samples, bytes, ACL_MEMCPY_DEVICE_TO_HOST), "samples D2H");
        for (unsigned r = 0; r < kRounds; ++r) {
            std::set<std::pair<bool, uint32_t>> ids;
            for (unsigned s = 0; s < kWorkers; ++s) {
                const auto &v = host[r * kWorkers + s];
                unsigned block = s / 3, rank = 3 * (2 * (block % 16) + block / 16) + s % 3;
                if (v.slot != s || (rank < readers ? (!v.begin || v.end <= v.begin ||
                                                      v.sum != count * values[separate ? s * kLineWords : 0]) :
                                                     (v.begin || v.end || v.sum)))
                    throw std::runtime_error(
                        "invalid record at round/slot " + std::to_string(r) + "/" + std::to_string(s)
                    );
                if (rank < readers) ids.emplace(s % 3 == 0, v.core);
            }
            if (ids.size() != readers) throw std::runtime_error("active core count mismatch");
        }
        check(aclrtFree(samples), "free samples");
        check(aclrtFree(words), "free words");
        check(aclrtDestroyStream(stream), "destroy stream");
        check(aclrtResetDevice(device), "reset");
        check(aclFinalize(), "finalize");
        std::ofstream out(argv[5]);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "round,slot,core_id,start_tick,end_tick\n";
        for (unsigned r = 0; r < kRounds; ++r)
            for (unsigned s = 0; s < kWorkers; ++s) {
                const auto &v = host[r * kWorkers + s];
                if (v.begin) out << r << ',' << s << ',' << v.core << ',' << v.begin << ',' << v.end << '\n';
            }
        out.close();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
#endif
