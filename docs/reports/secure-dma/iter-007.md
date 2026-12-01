# iter-007：双向固定缓冲 + ValueWait

更新：2026-09-09。状态：双向固定缓冲已实现，本地普通与 UBSan 验证通过；尚无本轮真机结果。

## 目标与版本

用户批准在本迭代采用固定全量缓冲，H2D/D2H 各保留 ValueWait + 一个加解密算子，Host 工作独立于流调度。暂不分段，也不预计算密钥流。

- Runtime 从本仓 `iter-007@4f299905` 继续；该提交是 2026-09-08 的小 H2D 回调 + 原生 DMA 方案。本轮实现 `1768de5ac`，Event 依赖与完成记录修复 `f0d043073`，Host 就绪与对外完成分离 `a1b19fbed`；以下最终 Runtime 证据对应最后一项。
- AICPU 从 `e7b13850`（iter-004 AES + iter-006 SmallCopy）建立 `iter-007`；SDF1 设备实现 `e937d15`。
- iter-005 保持备选；没有 acceptance 更新或真机安装。
- 同图不重叠 replay；图节点、不同图、卡与 Context 独立持有缓冲。

## 本轮机制

| 方向 | Host 独立处理 | 设备流 |
| --- | --- | --- |
| H2D | 加密 → 完整搬运 → 发布 FULL | ValueWait(FULL) → 解密并发布 EMPTY |
| D2H | 观察 FULL → 取回 → 解密交付 → 发布 EMPTY | ValueWait(EMPTY) → 加密并发布 FULL |

SDF1 控制块为 128 B/64 B 对齐，EMPTY/FULL 使用独立 cache line 内的 64-bit 状态字。密文仍为 CTR1，设备 AES 未改。H2D 随机 nonce 每轮刷新；D2H 随机初值由设备递增，溢出拒绝。详见 [设计说明](../../design/features/secure-dma-iter007.md)。

## 本地证据

2026-09-09 实施前重新构建旧 Runtime：22/22 通过。设备端新增测试先对旧 dispatch 运行，396 checks / 187 failures（旧实现不能识别 SDF1）；实现后固定协议 412 checks / 0 failures，完整 AICPU 5/5 CTest 通过。

| 项 | 当前结果 |
| --- | --- |
| AICPU 固定协议双向、两轮 replay | PASS |
| 1/15/16/17/65537/131089 B，尾长及完整大槽 | PASS |
| nonce 递增、进位、溢出拒绝、H2D nonce 匹配 | PASS |
| 错误状态、坏头/槽、Host Abort、缺密钥 | PASS |
| terminal 发布后立即撤销共享页 | PASS，成功/失败双向均覆盖 |
| legacy / SmallCopy / 设备 CTR 与 OpenSSL 差分 | 5/5 完整套件包含 |
| AICPU UBSan，`-O2 -Werror` | 5/5 PASS |
| Runtime 普通 / UBSan 完整套件 | 各 25/25 PASS；原 22 项使用关闭开关，新增 3 项验证固定路径 |
| Runtime + 真实 AICPU 配对、131073 B 双向、前序设备计算阻塞时 Host 提前准备 | PASS |
| eager/graph 连续两笔 H2D，在设备尚未消费第一笔时两槽均 FULL | PASS；对外 Stream/Event 此时仍 pending |
| D2H → Event → H2D，Host 交付被延迟时禁止提前读取源 | PASS，解除阻塞后使用新明文 |
| Host 交付延迟、Event 快照与异步依赖、重复自依赖和终态不可覆盖 | PASS |
| Host 生产者跨两跳 Event 后 eager/replay 拒绝提前读；10,000 次已完成 Event 等待不积累历史 | PASS |
| 30 轮 graph 地址/分配次数稳定、每轮 nonce 更新 | PASS |
| 三个不同密钥 Engine、两卡、交错 graph；分配/提交/传输/密钥错误及取消 | PASS |
| Runtime 公共 Event 枚举、真实 ValueWait dispatch、双端协议镜像 | PASS |
| 完整 Linux/CANN 产品构建、真实 STARS/DMA、设备 coherence | 未执行 |

工具路径为本机现有 `/tmp/ascend-ctr-tools/bin/{cmake,ctest}`，OpenSSL 为 `/opt/homebrew/opt/openssl@3`。宿主套件使用真实协议、算子、Host 队列/Engine/dispatcher；硬件传输和调度边界由 fixture 替代。完整 Stream/Event/CaptureModel 类没有链接进宿主套件，其生产接入仍需 Linux/CANN 构建验证；共享完成/图形状判断 helper、真实公共枚举与内部错误码已编译测试。不得把这些宿主证据写成产品全量编译或真机已通过。

Runtime 行为回归的 RED：`fixed_pair legacy-red` 将同一个超过 64 KiB、前序设备任务阻塞的场景送入旧路径，在“无回调、仅两个设备任务”的断言处失败；新路径通过。设备算子终态发布后立即撤销页、Host 取消后撤销目标页并迟到执行设备任务的测试用于检查退休时序。

Event 修复阶段的独立验证使用新建目录 `/tmp/secure-dma-iter007-final.x85sKL/{normal,ubsan}`：configure/build 分别退出 0 后才启动 CTest，均 25/25，编译无 warning/error。开发期曾发现 `fixed_public` 因错误码命名空间漏引入而构建失败，旧包装命令继续运行了旧二进制；该结果已作废，`f0d043073` 修正后以新目录完整重建结果为准。两项 Event 缺陷也分别先复现失败，再修复通过。

最终 Host 就绪修复 `a1b19fbed` 使用新目录 `/tmp/secure-dma-final-readiness` 和 `-ubsan` 后缀目录，全流程 fail-fast 退出 0，普通/UBSan 各 25/25，编译无 warning/error。修复前，连续两笔 H2D 测试在“第一笔设备消费被阻塞时两槽均 FULL”的断言处失败；修复后 eager/graph 均通过。根因是 Host worker 错把此前整笔拷贝对外完成作为准备门槛；现将 Host 访问就绪单独传播，H2D 发布 FULL 后即允许后续准备，D2H 仍须等明文交付。设备协议和算子数不变。

```bash
set -e
# Runtime 仓根目录；AICPU 默认使用相邻 checkout
cmake -S tests/secure_dma_host -B /tmp/secure-dma-iter007-fixed \
  -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3
cmake --build /tmp/secure-dma-iter007-fixed -j 8
ctest --test-dir /tmp/secure-dma-iter007-fixed --output-on-failure
cmake -S tests/secure_dma_host -B /tmp/secure-dma-iter007-fixed-ubsan \
  -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3 -DSECURE_DMA_UBSAN=ON
cmake --build /tmp/secure-dma-iter007-fixed-ubsan -j 8
ctest --test-dir /tmp/secure-dma-iter007-fixed-ubsan --output-on-failure

cmake -S ../aicpu -B /tmp/aicpu-iter007-fixed \
  -DSECURE_DMA_CTR_DIFFERENTIAL_TESTS=ON \
  -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3
cmake --build /tmp/aicpu-iter007-fixed -j 8
ctest --test-dir /tmp/aicpu-iter007-fixed --output-on-failure
```

## 当前支持边界

固定路径默认开启，`ASCEND_SECURE_DMA_FIXED_BUFFER=0` 回到旧安全路径。需要 David online Host；graph 需要 software SQ、单捕获流和串行 replay。节点上一轮的 Host 工作仍未结束时拒绝新轮，防止复用在消费中的槽。

捕获 Event、应用 Host 回调、条件/循环、多捕获流组合明确拒绝。eager 普通 Event 支持此前 Host 请求的快照和跨流异步依赖；IPC 边界不能跨进程携带 Host 完成记录，相关使用明确拒绝。已有或经 Event 继承应用 Host 回调/外部 IPC 生产者的流，其后续固定 H2D 和作为 replay 执行流也拒绝；生产者来源随 Event 记录冻结并跨流传递，不受后续 re-record 改写。普通前序设备计算不会阻止 Host 提前准备。

这些边界保留错误返回，不静默读取尚未生产好的数据；需要这些组合时用关闭开关保留旧安全路径。

## 真机定标口径

继续使用已安装的 acceptance 入口，不更改脚本。需要配套的新 Runtime 和识别 SDF1 的 AICPU 包；旧 AICPU 不识别 SDF1。

固定同一二进制、AES、上游补丁、卡与负载，交替进程测试：A 关闭 `ASCEND_SECURE_DMA_FIXED_BUFFER` 且关闭 `ASCEND_SECURE_DMA_NATIVE_H2D`，作为 iter-006 控制路径；B 开启固定缓冲路径。若单独对照 2026-09-08 的旧 iter-007，A 只关闭 FIXED_BUFFER、保留 NATIVE_H2D。

主指标是业务实际 secure 小拷贝的最终完成 p50/p95/p99 与 graph ITL。分别记录 H2D/D2H、API 提交、Host 准备/排队、数据搬运、Host 最终交付、预分配内存；按实际 secure 命中量归因。11 H2D + 1 D2H 是全部调用数，不能直接乘以安全地板预测收益。

本轮没有性能结论；STARS 等待、Host 状态读取和 worker 排队仍有成本。新的双向固定路径移除了回调启动和算子等待，但是否降低真机地板，留待同口径定标。

## 历史记录

2026-09-08 版本仅优化单片 ≤64 KiB H2D：阻塞准备回调 → 原生 DMA → SmallCopy 解密 → 退休回调，普通/UBSan 各22/22，本地40轮 replay。该版本没有真机收益证据。2026-09-09 用户将同一 iter-007 调整为本文双向固定缓冲方案，因此不能把旧方案测试或收益写成新方案结果。历史设计和报告可由 `git show 4f299905:docs/reports/secure-dma/iter-007.md` 读取。
