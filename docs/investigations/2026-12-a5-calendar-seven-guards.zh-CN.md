# A5 日历调度七个片段的主线复测与候选优化

2026-12-11，A 臂为 [20f8866a3](https://github.com/hw-native-sys/simpler/commit/20f8866a3)，B 臂为 [35284c1db](https://github.com/hw-native-sys/simpler/commit/35284c1db)。两端之间合入 #3465、#3526 和文档 #3534，因此本次差值衡量这段主线的总变化。原 PR 报告中 B 臂的测量提交是 c5664141f。[PR 原始对照](https://github.com/hw-native-sys/simpler/pull/3526)

已通过数值及计时校验 28/28 段，保留 140/140 个计时样本。固定使用物理卡 4 和 5，每段独占其中一张。 两对均降的片段有 C2A full、Full-wave MIX chain、Balanced MPMD diamond。 两对均升的片段有 SWA、C1A reindex、C1A reuse、Engram。 采集期间上游又合入 [#3519](https://github.com/hw-native-sys/simpler/pull/3519)、[#3518](https://github.com/hw-native-sys/simpler/pull/3518)、[#3517](https://github.com/hw-native-sys/simpler/pull/3517)。工作分支已快进到 7f52ef2b2；下表的主线均值始终对应开跑时固定的 35284c1db。

## 用例和计时

沿用历史七例的生产 HBG 日历执行口径。五个模型切片为冻结 rank 0 的输入、任务图和参考输出；两个合成图分别是六阶段 MIX 链和四任务 balanced diamond。回放工具按当前 ABI 编译，两个版本使用相同业务 callable、输入和数值校验。PR 没有公布七个 callable 的逐一哈希，因此只能确认本机两个版本的输入一致。每个 case 固定一张 A5 卡，分四次独立占卡执行 A1/B1/B2/A2；每段预热 3 轮后计 5 轮。设备 runtime 及工具链使用 CANN 9.3.0、PTO-ISA b226bae3f；两臂强制验证 A5 calendar runtime mode 5。主指标是 L0 AICore wall（首个 kernel 开始至最后一个 kernel 结束，日志键为 `chip.run.runner_run.aicore_wall`），表内均为 µs，负差值表示耗时下降。两对方向按 B1−A1 和 B2−A2 判断，不能代替跨批次的置信区间。[七例原始定义](https://github.com/hw-native-sys/simpler/tree/292e3d1532fcf2ed67e111f80f289619375b7460/tests/fdwic/dsv41_scheduler)

| Case | A1 | B1 | B2 | A2 | 基线均值 | 主线均值 | 主线 − 基线 | 分段一致性 |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| SWA | 119.936 | 123.099 | 120.229 | 118.908 | 119.422 | 121.664 | +2.243 (+1.88%) | 两对均升 |
| C2A full | 169.795 | 165.355 | 167.008 | 169.836 | 169.816 | 166.181 | -3.635 (-2.14%) | 两对均降 |
| C1A reindex | 215.660 | 217.594 | 218.285 | 214.784 | 215.222 | 217.940 | +2.717 (+1.26%) | 两对均升 |
| C1A reuse | 131.761 | 135.117 | 134.554 | 132.537 | 132.149 | 134.835 | +2.686 (+2.03%) | 两对均升 |
| Engram | 92.501 | 95.009 | 95.373 | 93.132 | 92.817 | 95.191 | +2.374 (+2.56%) | 两对均升 |
| Full-wave MIX chain | 9.785 | 9.319 | 9.576 | 10.160 | 9.973 | 9.448 | -0.525 (-5.26%) | 两对均降 |
| Balanced MPMD diamond | 2.583 | 2.564 | 2.613 | 2.631 | 2.607 | 2.589 | -0.018 (-0.70%) | 两对均降 |

[逐轮原始样本及上板任务号](2026-12-a5-calendar-seven-guards.csv)。

本轮 C1A reindex 在相同基线提交上的均值为 215.222 µs，原 PR 记录为 153.208 µs。未取得原 PR 的逐例二进制哈希及逐轮日志，无法定位这 62.014 µs 差异的来源。各用例应在本批 A/B 内比较。

运行目录为 `/data/disk2/users/wangkai/calendar-guard-main.3pfmAdpg`。`fixture-tools/bundles.json` 记录用例哈希与规模，`results/<case>/<segment>/` 保留原始 L0 时钟、数值校验和占卡日志。

## 三个方向的排查

**优先做一次参数指针复用。** 后继参数预取成功时，`percounter_prefetch_calendar_arguments` 已读当前副本的 `dispatch.args_address`。跨行保存的是布尔值；正式绑定仍要读同一副本的 `binding.args_address`。本次 B 臂 AICore ELF 的源码映射中，预取处和绑定处都能找到偏移 +8 B 的 `LD_IO.b64`（例：PC `0x47754` 和 `0xd1a4`）。两个 PC 来自静态反汇编，不能当作同一动态调用的证据。可把预取成功的指针连同后继行身份传给绑定，遇到跳行、predicate 或异常时走原回退；已有提前绑定的行不能重复算。预期是**每次命中最多少一次 64 位加载**。先分别统计每核实际命中次数，检查两类核 ELF 的 spill/reload，再在关闭诊断的二进制上测七例。首先看 C2A full、C1A reindex，短 diamond 用来发现省一次 load 却增加分支的情况。[预取与绑定](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/aicore/lane_loop.h#L347-L381) · [跨行状态](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L1116-L1129)

**同址读先查外部等待描述符的实际地址。** 四副本已经分散 dispatch、参数槽和 Tensor 描述符。Host 为需要轮询且不能内嵌等待项的任务分配一次外部表，再把同一个偏移填到各角色槽。生成四份 dispatch 时，只有内嵌项的偏移会跟着副本移动。普通单项 wait 随角色槽分散；访问外部表的行则通过 `image + binding.waits_offset` 找外部表，然后读 `waits[i].read_cmd`。用采集或导出的日历按实际运行划分内嵌/外部、wait 条数、不同读者组的有效地址以及时间交集。只有发现多个组在热点阶段反复读同一个外部描述符，才值得用等额内存的 1/4 地址对照实验。复制对象应限于只读描述符，计数器地址和通知语义必须保持一致。测试中应同时保留内嵌单项 wait 作为对照。旧热读微基准在 96 核 × 100 次时，`LD_IO.b64` 同址/独址都是 1.0800 µs；显式 `LD_DEV.b64` 是 114.2365/13.6095 µs。前者不能排除真实冷读问题，后者不能作为日历字段读取存在同等竞争的证据。[Host 分配外部表](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/host/calendar_image.cpp#L203-L209) · [各角色保存同一偏移](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/host/calendar_image.cpp#L255-L269) · [等待表选址](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L1242-L1248) · [微基准及控制变量](2026-12-a5-calendar-gm-read-contention.zh-CN.md)

**I-cache 和 D-cache 分开试。** I 路径把入口地址向下对齐到 2 KiB 窗口后发出 preload。可先统计每个 worker 连续请求同一个窗口的比例，只在发出 I-cache 指令的位置跳过紧邻的重复 hint。保留行上的 `CALENDAR_EXEC_PREFETCH_SUCCESSOR`，因为行尾还用它判断是否读取后继的屏障标记并提前发信号。D 路径对参数向量以 64 B 为步长，对 Tensor 描述符按结构步长发 hint。建议固定 I 策略，分开比较参数槽和描述符的提前预取/绑定时预取，并记录有多少预取真的跨过一段等待。L0 AICore wall 判定净收益，另采诊断数据区分命中、指令成本和缓存挤出。小 MIX/diamond 对新增指令敏感，C2A full/C1A reindex 用于看大任务的净效应。窗口相同不能推断指令仍在缓存。[I/D 预取实现](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/aicore/lane_loop.h#L326-L351) · [行尾屏障信号也使用该标志](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L1457-L1474) · [后继预取条件](https://github.com/hw-native-sys/simpler/blob/35284c1db9c567e8f85511defdf936d2d2951be7/src/a5/runtime/host_build_graph/aicore/calendar_loop.h#L1134-L1197)

## 已有改动的覆盖范围

- 已合入 [#3506](https://github.com/hw-native-sys/simpler/pull/3506) 和 [#3510](https://github.com/hw-native-sys/simpler/pull/3510) 已减少无用的 GM 读、复用 Host 提示和后继函数入口。[#3514](https://github.com/hw-native-sys/simpler/pull/3514) 将 Graph 日历展开前移到 START 前；旧的 Graph materialized 水位快路径不能原样搬到当前代码。[#3526](https://github.com/hw-native-sys/simpler/pull/3526) 已实现四组只读副本。
- 在查阅时仍开放的 [#3457](https://github.com/hw-native-sys/simpler/pull/3457) 涉及等待轮询，[#3425](https://github.com/hw-native-sys/simpler/pull/3425) 涉及 ready 行与等待路径。试验外部 wait 表前需重新核对两者。[#3527](https://github.com/hw-native-sys/simpler/pull/3527) 处理 Host 热绑定缓存，[#3531](https://github.com/hw-native-sys/simpler/pull/3531) 处理 Host 日历切分检查，两者与核上参数指针复用处在不同阶段。[#3500](https://github.com/hw-native-sys/simpler/pull/3500) 已关闭。

计数时应区分“以 GM 地址为目标的动态标量 load 数”和“穿过缓存后到达外部存储的实际事务数”。前者可通过路径计数乘以反汇编中的 load 数估算；后者还受缓存命中、合并和预取影响。以上三个候选均未进入 A/B 两臂，本轮时间差不能当作任何一个候选的收益。

已有一组区分读取对象的历史对照。在 9c0d95a1e 的六阶段合成实验中，仅分散调度描述符时，四地址减一地址的两批配对平均值为 −0.0945、−0.0197 µs，两批区间均跨零。改为分散业务 kernel 显式设备读的 payload 时，均值为 −0.4784、−0.4544 µs，两批区间均在零下。两者是不同的读取路径。因此在扩展日历副本前，应先找出具体字段和具体 load；业务 payload 分散值得单测，但需要确定数据只读周期、分发成本及更新语义。该实验早于当前主线。
