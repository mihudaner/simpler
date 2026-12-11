#!/usr/bin/env bash
set -euo pipefail
src=$(dirname "$(realpath "$0")")/probe.cpp
sdk=${ASCEND_HOME_PATH:?source the CANN environment first}
isa=$(realpath "${1:?usage: build.sh PTO_ISA_ROOT OUT_DIR}")
out=$(realpath -m "${2:?missing output directory}")
mkdir -p "$out"
"$sdk/bin/ccec" -xcce -O2 -std=c++17 -fPIC -DREGISTER_BASE -DPROBE_DEVICE --cce-aicore-arch=dav-c310 \
    -mllvm -cce-aicore-dcci-insert-for-scalar=false -mllvm -cce-aicore-addr-transform \
    -I"$isa/include" -I"$sdk/include" -I"$sdk/pkg_inc" -I"$sdk/pkg_inc/runtime/runtime" \
    -c "$src" -o "$out/kernel.o"
"$sdk/bin/ccec" --cce-fatobj-link -shared "$out/kernel.o" -o "$out/libreadcase.so" -L"$sdk/lib64" -lruntime
"${CXX:-c++}" -O2 -std=c++17 -I"$sdk/include" "$src" -L"$out" -lreadcase -Wl,-rpath,'$ORIGIN' \
    -L"$sdk/lib64" -lascendcl -lruntime -o "$out/probe"
