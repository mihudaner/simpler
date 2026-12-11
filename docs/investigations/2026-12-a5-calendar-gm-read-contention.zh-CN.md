# A5 日历调度中的 GM 同址读：实际指令与并发测量

## 先看结论

T21 调度时，最明确的同址候选是不同 cluster 的**同一任务、同一逻辑角色**读取同一个 `CalendarDispatch` 的同一字段。在 PR #3490 采集使用的设备二进制中，`kernel_entry`、`args_address` 编译成 **`LD_IO.b64`**；显式 `__builtin_cce_ld_dev` 在对照探针中编译成 **`LD_DEV.b64`**。名为「GM access」的泳道横条还包含指针计算、本地判断或预取，不能把整段时间当作一条 load 的延迟。

**本机板测。** 在 Ascend950DT_9582 的 2 号卡上，`LD_IO.b64` 的 24 对同址/独址对照中，整轮 P50 的绝对差均不超过 **1 ns**。显式 `LD_DEV.b64` 的 24 对全部出现同址慢化，耗时为独址的 **1.67–8.96 倍**。每轮复用已读过的地址，结果适用于该条件下的调度描述符读取。

**调度四副本实测。** 六段 MIX 链中，只分散末任务的 `CalendarDispatch`，两批都未测到稳定的整链收益。三个连续的全核 Graph 中，分散 96 核轮询的 `calendar_ready` 进度字，六组 L0 AICore wall 全部缩短，配对平均少 **0.545 µs**。

## 提交 PR #3526 前的两组四副本实测

两组均在 2026-12-10 的 A5 上完成。表中时间是整个用例的 L0 AICore wall，单位为 µs。配对差取四地址减单地址，负值表示分散读取更快。两组的代码和运行用例各自固定。[后续 PR 的实现和 EP2、七片段数据](https://github.com/hw-native-sys/simpler/pull/3526)

| 用例和读取对象 | 单地址 | 四地址 | 配对平均差 | 配对平均差的 95% 区间 |
|---|---:|---:|---:|---:|
| 六段 MIX 链，末任务调度描述符，首测（均值） | 8.6936 | 8.5991 | −0.0945 | [−0.2508, +0.0432] |
| 六段 MIX 链，同一描述符实验，复测（均值） | 8.6314 | 8.6117 | −0.0197 | [−0.0992, +0.0647] |
| 三个连续全核 Graph，就绪进度字（P50） | 11.2585 | 10.7175 | −0.5455 | [−0.5892, −0.4985] |

**描述符实验（`9c0d95a1e`，6 号卡）。** 只改第六个任务 T5。Host 为 AIC、AIV0、AIV1 三个角色各分配四份相同的 `CalendarDispatch`。以 AIC 为例，单地址组的 32 核全读第 0 份，四地址组按 `cluster % 4` 选副本，每 8 核读一份。两组的描述符占用相同，`args_address` 仍指向同一参数区。每批 50 组配对，四地址更快的分别有 25 组和 28 组，两批区间都跨零。[实验补丁（本机）](/data/disk2/users/wangkai/a5-main-gm-9c0d95a1e/dispatch-layout.patch) · [逐轮 CSV（本机）](/data/pyptouser/wangkai/var/a5-gm-six-stage-9c0d95a1e/rounds.csv) · [汇总中的 metadata 与 metadata-repeat（本机）](/data/pyptouser/wangkai/var/a5-gm-six-stage-9c0d95a1e/summary.json)

**进度字实验（`d23b51913`，5 号卡）。** 在这个版本中，AICPU 准备好 Graph 参数后发布 `calendar_ready`，32 个 AIC 和 64 个 AIV 通过 `LD_DEV.b64` 等待进度。原版 96 核读一个地址，实验版发布四份相同进度，每 24 核读一份。自然调度下交错跑 6 组，每版保留 288 轮，P50 降低 4.81%。另做写入量相同的对照，两组都由 AICPU 写四份，仅切换核的读取地址，40 组配对平均仍少 **0.464 µs**（95% 区间 [−0.627, −0.316] µs）。[历史版本的就绪等待](https://github.com/hw-native-sys/simpler/blob/d23b519134cd8ca7999af0a08480d8795acb8570/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L361-L374) · [逐轮 CSV（本机）](/data/pyptouser/wangkai/var/a5-ready-d23b51913/net.csv) · [六组配对汇总（本机）](/data/pyptouser/wangkai/var/a5-ready-d23b51913/net.json) · [固定写四份的对照（本机）](/data/pyptouser/wangkai/var/a5-ready-d23b51913/stats.json) · [96 核泳道图（本机）](/data/pyptouser/wangkai/var/a5-ready-d23b51913/watermark.png)

## 从泳道标签到机器指令

采集基线为主线 `fec262140` 合入 PR 提交 `a671f636d`，集成提交 `b7017c3d3`。本分支从包含 #3490 的 `d805d5a67` 建立；下列 `calendar_loop.h`、`lane_loop.h` 在这两个构建源码版本间一致。反汇编使用**原采集本身**的 `aicore_kernel.o`，其 SHA-256 与 `capture.json` 一致，值为 `6ee4997c2621700ae54423b0ada7bd80462851dc529a00804548d28896b8d463`。下表 PC 是该 ELF 中由调试行表映射到源码的一处实例；一个内联函数在不同实例中可使用不同寄存器和 PC。

| PR 泳道中的阶段 | 源码对象与指令证据 | 同址判断 |
|---|---|---|
| Read row flags and set up binding | `row->flags` 对应 `0x1be0 LD_IO.b16 X3,[X0],#14,#0`；`row->mix_delta` 对应 `0x1be4 LD_IO.b32 X2,[X0],#4,#0`。 | 每个 worker 有自己的 16 B 执行行。同一结构里的两个字段也有不同偏移。相邻行可能共用缓存行。 |
| Load row binding | 同一描述符中，`kernel_entry` 为 `0x2d74 LD_IO.b64 X1,[X0],#0,#0`，`args_address` 为 `0x2d78 LD_IO.b64 X6,[X0],#8,#0`。这里只读出参数指针。 | Host 按任务、逻辑角色分配绑定槽，不按 block 单独分槽。不同 cluster 上的 T21/V0 可读同一槽的 `kernel_entry`；本簇 C、V0、V1 不能因任务号相同就算同址。 |
| Read and prefetch successor binding | 后继描述符预取可见 `0x437f4 DC_PRELOADI [X7],#0`（立即数偏移）；条件读取后继入口另见 `0x43808 LD_IO.b64`。参数行预取 helper 可见 `0x2e4c DC_PRELOAD [X6],X3`（寄存器偏移）。 | 计在当前 T21 名下，目标由各核下一行决定。第一轮 Cluster 29/V0 的目标是 T22[61]。预取请求、普通字段读和输入屏障各有不同语义。 |

[核侧读行](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L1008-L1025) · [绑定加载](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L873-L916) · [Host 绑定槽索引](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/host/calendar_template.cpp#L130-L169) · [后继预取](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L1126-L1152)

在三份 `scheduler.json` 中，固定 Cluster 29/V0、worker 90、T21[25]，按设备周期筛选同一 T21 的其他 V0，取与该核 `Load row binding` 区间有交集的 worker：

| 轮次 | worker 90 绑定区间 | 与该区间相交的其他 V0 |
|---|---:|---|
| 第一轮 L2 | 0.502 µs | 56、64、86 |
| 第二轮 L2 | 0.495 µs | 56、86 |
| 第三轮 L2 + L0 | 0.497 µs | 56、86、88、94 |

这些是分别与 worker 90 区间相交的核。相交并不要求这些核在同一瞬间读同一字段；原泳道没有逐指令发起时间或访存地址。T21 有 32 个 cluster，每个 MIX 逻辑角色最多 32 个成员。微基准用 96 个读取者是为了测压力上限，业务上的 32 个 V0 与 32 个混合核也要区分。

## 已有 A5 读数的适用范围

2026-11-19，Ascend950DT_9581，设备 2，任务 `task_20261119_171246_186161116119`。从此前归档的 `a5-gm.csv.xz` 重算，筛选 `gm_ldst_read` 并去掉第 0 轮，保留 **192 轮 × 96 个核**。每轮以最早开始为零，按各核结束时间排序，再跨轮取均值：

| 同一轮中的完成名次 | 第 1 个 | 第 48 个 | 第 96 个 |
|---|---:|---:|---:|
| 96 核同址、每核一次 32 位 `ld_dev` | 0.073 µs | 0.866 µs | 1.660 µs |

第 48 名的 0.866 µs 也发生在 **96 核同时参加**的实验中，不能当作“只启动 48 个读取者”的结果。该组缺少每核独址基线，无法从上述数字分离同址代价。[旧报告与原始 CSV](https://github.com/mihudaner/simpler-a6/tree/a1b5a4b2d68cd8bfe6b522c3cac92b1add6258d7/tests/fdwic/a6_dsv41_scheduler/results/002-hbg-same-address-access)

## 64 位读实测（96/96 组）

2026-12-09，Ascend950DT_9582，物理设备 2。每格依次为 **同址 / 每核独占一行**，单位 **µs**。取每轮从最早核开始到最后一核结束的窗口，再取 40 轮的中位数（P50）。列是**每核**的读次数。每个配置独占设备执行，均校验读值、参与核数和计时区间。

**看哪张表？** 在 PR #3490 的采集二进制里，日历执行行的 `flags`、`mix_delta` 走 `LD_IO.b16/b32`；绑定描述符的 `kernel_entry`、`args_address` 走 `LD_IO.b64`。第一张表直接对应后两个字段的读指令。第二张表由探针显式调用 `__builtin_cce_ld_dev` 产生。按项目的 A5 硬件模型，它绕过核内 Scalar DCache，仍走 L2。实验记录了耗时，未采集逐级缓存命中。[项目 A5 缓存模型](../hardware/cache-coherency.md#a5-scalar-scheduling-premises)

**日历调度还会在哪儿用 `LD_DEV`？** 遇到 `CALENDAR_WAIT_GM_TARGET` 时，核按命令指向的 GM 地址反复读 64 位进度值 `*watermark`，直到达到 `target`。这里的 `percounter_gm_read` 显式调用 `__builtin_cce_ld_dev`。另一个实例是等待 `calendar_barrier_defer_pending` 清零，原采集 ELF 在 PC `0x4010` 发出 `LD_DEV.b64`。这些是按条件执行的等待路径。判断 T21 是否承担了该代价，需要看它实际走的等待分支。[GM 进度等待](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L369-L374) · [GM 读取实现](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/runtime/scheduler/gm.h#L97-L105) · [屏障等待](https://github.com/hw-native-sys/simpler/blob/a671f636d86531ca7fdd95331df0f5d376dfb324/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L624-L630)

**“10 次”怎么读？** 以 96 核第一张表为例，每核对固定地址读 10 次，共执行 960 次读；从最早核开始循环到最晚核结束，整轮 P50 为 0.1470 µs（147 ns）。同一组逐核统计中，单核完成整个 10 次循环的 P50 为 0.1060 µs（106 ns），除以 10 为每次摊销 10.6 ns，包含累加、循环和计时开销。行首的核数表示参与核数，左值对应所有核读同一个字，右值对应每核读自己独占缓存行中的一个字。

### 调度字段读 `LD_IO.b64`

| 读取核数（AIC + AIV） | 1 次 | 5 次 | 10 次 | 20 次 | 50 次 | 100 次 |
|---|---:|---:|---:|---:|---:|---:|
| 16（6 + 10） | 0.0510 / 0.0520 | 0.0930 / 0.0930 | 0.1470 / 0.1470 | 0.2560 / 0.2560 | 0.5620 / 0.5620 | 1.0770 / 1.0770 |
| 32（11 + 21） | 0.0530 / 0.0530 | 0.0940 / 0.0940 | 0.1480 / 0.1480 | 0.2550 / 0.2540 | 0.5635 / 0.5640 | 1.0790 / 1.0790 |
| 48（16 + 32） | 0.0530 / 0.0530 | 0.0950 / 0.0940 | 0.1480 / 0.1480 | 0.2540 / 0.2550 | 0.5635 / 0.5640 | 1.0790 / 1.0790 |
| 96（32 + 64） | 0.0530 / 0.0535 | 0.0950 / 0.0950 | 0.1470 / 0.1470 | 0.2565 / 0.2570 | 0.5645 / 0.5640 | 1.0800 / 1.0800 |

### 显式设备读 `LD_DEV.b64`

| 读取核数（AIC + AIV） | 1 次 | 5 次 | 10 次 | 20 次 | 50 次 | 100 次 |
|---|---:|---:|---:|---:|---:|---:|
| 16（6 + 10） | 0.3270 / 0.1960 | 1.3450 / 0.6205 | 2.5445 / 1.1485 | 4.8895 / 2.2295 | 12.0710 / 5.4635 | 22.3340 / 11.7820 |
| 32（11 + 21） | 0.5390 / 0.2470 | 2.2860 / 0.7840 | 4.4905 / 1.4575 | 8.8690 / 2.7460 | 21.9070 / 6.6090 | 40.7755 / 13.5335 |
| 48（16 + 32） | 0.7350 / 0.2480 | 3.2055 / 0.8075 | 6.2900 / 1.4560 | 12.4320 / 2.7655 | 28.8935 / 6.8580 | 57.6260 / 13.5215 |
| 96（32 + 64） | 1.3295 / 0.2535 | 6.1930 / 0.8265 | 12.2870 / 1.4950 | 24.4685 / 2.8555 | 61.0175 / 6.8090 | 114.2365 / 13.6095 |

- **并发数的影响。** 固定每核读一次，参与核数从 16 增至 96，`LD_DEV.b64` 同址窗口从 0.3270 增至 1.3295 µs，独址窗口从 0.1960 增至 0.2535 µs。同址/独址的比值按 16、32、48、96 核依次为 **1.67、2.18、2.96、5.24 倍**。
- **循环次数的影响。** 固定 96 核，`LD_DEV.b64` 的同址代价持续存在。每核 50 次时比值最大，为 **8.96 倍**；100 次时为 **8.39 倍**，整轮多用 **100.6270 µs**。在相同的 96 核、100 次条件下，`LD_IO.b64` 的两种布局均为 **1.0800 µs**。

各配置的起跑偏差 P50 为 0.0390–0.0450 µs。每个配置含一批 40 轮计时，板间和不同批次的重复性尚未测量。解释接近 1 的比值时，应结合每组的 P95、起跑偏差及绝对差值。

[逐配置的 P50/P95、起跑偏差、单核 P50 和队列任务号](2026-12-a5-calendar-gm-read-contention.csv) · [原始逐核 CSV 和任务日志（本工作树）](/data/pyptouser/wangkai/simpler-gm-contention/build/gm-read-study/capture-20261209/)

每格交叉两条指令与两种地址布局，共 4 × 6 × 2 × 2 = 96 个配置。**业务相关的首要比较是 `io/shared` 对 `io/private`**，`dev` 是显式 `ld_dev` 对照。编译器在这个独立翻译单元中把普通 volatile 读生成为 `LD.b64`，因此 `io` 分支用内联汇编固定为采集 ELF 中实际看到的 `LD_IO.b64`。AIC 和 AIV 的最终读循环均已反汇编确认，每次回边经过一条目标 load。

**有多少核真的同时在读循环里？** 对每轮的逐核计时区间 `[begin, end)`，统计同一时刻最多有几个区间重叠，再取 40 轮中位数。对 `LD_IO.b64` 同址，16、32、48、96 个参与核各读一次时，峰值重叠分别为 **9、17、24、48 个核**。各读 5 次时，40 轮中每轮均观察到全部 **16、32、48、96 个核**的计时区间重叠。96 核各读一次时，显式 `LD_DEV.b64` 的同址、独址两组均在 40 轮中每轮观察到 96 个区间重叠。区间重叠只能证明这些核同时处在计时代码内，逐条 load 是否在同一周期向 GM 发出仍需硬件访存轨迹验证。

- **控制变量。** 每次固定启动 32 个 MIX block（32C + 64V），所有核参加两道同步屏障，只有选中核在计时区间执行读。按逻辑 block 在两个半区交替选择，再依次选 C/V0/V1；没有假定逻辑半区对应物理 Die。shared 的所有核读同一个字，private 的每个核读独占的 64 B 槽首字，地址在循环内不变。两个模式的核集合、指令、循环与校验相同。
- **计时边界。** 每个配置共 41 轮，丢弃第 0 轮。第一道 MIX 屏障后各核读 SYS_CNT，循环累加每次返回值，在结束读钟前显式消费总和。第二道屏障、按核写样本和 D2H 校验均在计时外。Host 核验轮次、槽位、独立活动核数和读值。轮间不驱逐目标缓存行，这里测重复读取；单轮首次读也不等于冷缓存读。
- **结果指标。** 以 A5 的 1 GHz SYS_CNT 换算。每轮并发窗口为 `max(end) − min(begin)`，40 轮报 P50/P95；另报起跑偏差 `max(begin) − min(begin)` 的中位数和所有核本地 `end − begin` 的中位数。先在同指令、同核数、同次数下取 `shared P50 / private P50` 及时间差，再沿核数和次数比较。若两种布局一起变慢，还要看起跑偏差与共同的循环成本。`窗口 / 次数` 是批次摊销时间，包含记钟与循环开销。
- **对 T21 的意义。** 实际绑定阶段通过 `LD_IO.b64` 读取入口和参数指针，当前热地址对照没有测出随并发增大的同址慢化。将 0.5 µs 的绑定泳道归因于该字段的同址竞争，还缺少真实业务中的冷读比例、逐指令时刻和地址证据。此实验也未单独测量行标志的 16 位读、`mix_delta` 的 32 位读或预取指令。

## 构建、上卡与统计

在仓库根目录加载 CANN 环境，PTO-ISA 取 `pto_isa.pin`（本次编译为 `b226bae3f`）。[探针源码](../../tools/cann-examples/gm-read-contention/probe.cpp) · [构建脚本](../../tools/cann-examples/gm-read-contention/build.sh) · [统计脚本](../../tools/cann-examples/gm-read-contention/summarize.py)

```bash
out="$PWD/build/gm-read-study"
bash tools/cann-examples/gm-read-contention/build.sh "$PTO_ISA_ROOT" "$out"
"$ASCEND_HOME_PATH/bin/llvm-objcopy" --dump-section ".aicore_binary=$out/probe.elf" "$out/kernel.o"
"$ASCEND_HOME_PATH/bin/llvm-objdump" -d "$out/probe.elf" | rg 'read_case_mix_ai[cv]>:|LD_(IO|DEV)\.b64'
```

同卡对照时将 `CARD` 设为队列可调度的一张卡。每次提交只运行一组配置；使用新目录保留独立复测，不覆盖已有 CSV。例子按同指令、同并发度、同次数交替提交两种布局；复测可交换 shared/private 顺序。

```bash
task-submit --help
task-submit --skill
```

```bash
set -e
: "${CARD:?set CARD to the selected physical device}"
out="$PWD/build/gm-read-study"
batch=$(mktemp -d "$out/capture-XXXXXXXX")
for op in io dev; do
    for n in 16 32 48 96; do
        for k in 1 5 10 20 50 100; do
            for layout in shared private; do
                file="$batch/$op-$layout-$n-$k.csv"
                task-submit --device "$CARD" --timeout 3600 --max-time 180 \
                    --run "cd '$PWD' && .claude/skills/onboard-arch-precheck/check.sh a5 && '$out/probe' '$n' '$k' '$op' '$layout' '$file'"
                test -s "$file"
                python3 tools/cann-examples/gm-read-contention/summarize.py "$file" "$n" > "${file%.csv}.summary"
            done
        done
    done
done
```
