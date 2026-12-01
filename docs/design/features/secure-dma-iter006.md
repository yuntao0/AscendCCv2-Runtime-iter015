# iter-006：小拷贝资源复用与双状态字协议

主要目标是小 D2H 的固定开销。本轮在资源复用基础上增加独立 SmallCopy 协议，修改 Runtime 和 AICPU 两端。CTR 密文槽格式及 `[callback][operator]` 流顺序不变；SmallCopy 使用新魔数，必须成对部署本轮两仓。新 AICPU 同时接受旧协议。

2026-09-08 组合基线更新：AICPU 合入报告 iter-004 的四路 AES 汇编核，当前 iter-006 为“四路 AES + 资源复用 + SmallCopy”，不含 iter-005 多核。Runtime Host 继续使用 OpenSSL。历史真机数字、原始版本和本地合入记录见 [迭代报告总览](../../reports/secure-dma/README.md)；组合版本性能待真机验证。

## 多卡和多 Context

| 所有者 | 资源与生命周期 |
| --- | --- |
| Runtime Device 实例 | 共享 2 个 Host worker、4 MiB 空闲缓存预算；不同 Device 独立。Runtime 按 deviceId / tsId 保有 Device，避免仅用数字卡号混用资源。 |
| Context Engine | 独立密钥快照、算子注册、在飞请求列表和缓冲池。Context 之间不借用缓冲。 |
| 请求 | 独占控制块、DeviceRing、HostRing；每轮刷新 nonce 和状态。Host 清理完成且观察到设备 STOPPED（旧协议为 deviceDone）才可复用。 |
| Capture 节点 | 稳定通道和预留拒绝描述符；同一通道的准备、发布、退休按轮次串行。 |

关闭 Context 时先关闭自身入口、排空自身请求、释放自身空闲缓冲。共享执行器继续服务同卡的其他 Context，最后一个 Engine 释放后才回收 worker。仅收到超时或提交错误不能证明设备停止；相关设备分配保留到 driver reset，Host staging 在 Host 工作结束后释放。

## SmallCopy 协议

默认单 chunk 且 `1 <= length <= 65536` 走 SmallCopy。`ASCEND_SECURE_DMA_SMALL_COPY_MAX` 在进程首次路由时读取一次，范围 0..65536，0 关闭；无效值记录错误后采用 65536。多 chunk 或超限请求走旧协议，graph 在 capture 时冻结选择。旧 AICPU 不识别新魔数；与旧算子配合时必须在启动前将此变量设为 0。

每笔请求使用 64 B 描述符，设备槽仍是 40 B `CTR1` 头加等长密文。描述符只在初始化时整块写入；之后两端各写自己的 32 位状态字。

| 偏移 | 字段 | 作用 |
| --- | --- | --- |
| 0 / 4 | magic / direction | `SDM1` / H2D 或 D2H |
| 8 / 16 | srcAddr / dstAddr | 当前业务源、目的地址 |
| 24 / 28 | totalLength / reserved | 真实字节数 / 0 |
| 32 | deviceSlotAddr | 本请求独占密文槽 |
| 40 / 52 | nonce[12] / reservedNonce | 本请求完整随机 nonce / 0 |
| 56 | hostCommand | Host 独写：PENDING、INPUT_READY、ACK、ABORT |
| 60 | deviceEvent | 设备独写：PENDING、CIPHER_READY、STOPPED_OK 或 STOPPED_ERROR(code) |

状态流程：

```text
H2D  callback → Host 加密 → 发送密文 → INPUT_READY
                                          ↓
                             设备解密 → 清理密钥 → STOPPED

D2H  设备加密 → CIPHER_READY → Host 取密文并解密到业务目的 → ACK
                                                              ↓
                                                 设备清理密钥 → STOPPED
```

每笔 eager、每轮 replay 均产生新的 12 B 随机 nonce，由加密方精确使用一次；不会把后四字节改成 chunk 序号。消费方比较槽头 nonce 与描述符 nonce，拒绝错轮次/错路由的槽；这项一致性检查不改变 CTR 无认证的性质。

设备发布 CIPHER_READY 之前完成槽写入。Host 必须单独读到 ready 后才取密文，不能把一次状态加 payload 的 DMA 读取当作原子快照。D2H 的 ACK 只在用户目的明文写完后发送，设备等待 ACK 后才返回。STOPPED 编码终态及错误码，且必须是设备对请求内存的最后访问；Host 收到 ACK 不构成释放依据。

| 模式 | H2D 最少跨界拷贝 | D2H 最少跨界拷贝 |
| --- | --- | --- |
| eager | 4：描述符、密文、INPUT_READY、STOPPED 读取 | 5：描述符、READY 读取、密文、ACK、STOPPED 读取 |
| graph 每轮 | 6 | 7 |

以上包含一次 payload，假定首次轮询即就绪、trace 关闭且无错误。graph 额外包含 `ctrlAddr` 发布和 Host 清理；capture 的一次性初始化另计。这是代码路径调用数下限，实际未就绪轮询会增加调用，不能直接视为真机延迟或硬件总线 RTT。SmallCopy 没有 hostUp/deviceUp、chunkState 数组、热路径指纹交互、独立 status 读取或 transferState 写回。

图通道保留 64 B 布局，用 `SGM1` 区分；设备只消费 `ctrlAddr`。nonce 已在新描述符里，replay 无需单独写 Channel nonceSeed。先初始化描述符再发布地址，上一轮 Host 清理完成后才允许下一轮发布。同一 graph 的并发 replay 仍不受支持，单槽不提供多个设备消费者的原子领取；不同 Context、不同图节点的资源保持独立。SmallCopy 不写逐阶段设备 trace 点；错误码走 deviceEvent，Host 错误与完成日志不增加跨界读取。

## 资源与调度

- 修正短传输误分片：默认 chunk 为 1 MiB 时，16 / 64 / 256 KiB 各为 1 片；显式较小 chunk 配置仍生效。
- 单 chunk 且长度不超过 64 KiB 的请求按 4 / 16 / 64 KiB 容量借用缓冲；传输长度仍为真实长度。缓存只限制空闲资源，活跃请求不会因缓存预算耗尽而互相覆盖。更大或多 chunk 请求使用未缓存分配。
- SmallCopy 一次写入 64 B 描述符；旧协议一次写入控制块头和全部 EMPTY 状态，均省去独立的设备 MemSet。
- callback 激活请求，常驻 worker 每次推进一个协议阶段。等待设备时让出 worker，20 µs 后重试；空队列用条件变量等待，避免把阻塞的整笔 RunHostSide 放进固定线程池。
- H2D 在 callback 生效后才读取源数据；D2H 解密到用户目的地址后才发布 ACK（旧协议为 chunkDone），设备完成仍意味着 Host 明文已可读。
- replay 的内存准备移出回调线程；上一轮清理结束后才允许下一轮发布控制地址，避免迟到的 Clear 覆盖下一轮。每轮采用新 nonce。

资源长期持有、请求独占借用和空闲时休眠借鉴了 303 `cc_manager_0815`。这里将 worker 与缓冲数量分开，保留 Context 边界；没有采用 303 的固定六 worker、大块双缓冲或 1 ms 轮询参数。

## 异常和验证

replay 准备失败会发布无 payload 的拒绝控制块，让 AICPU 按匹配的协议返回 BAD_ARGS。请求对象或队列本身分配失败时，回调使用 capture 时预留的描述符；若前一轮还在使用通道，拒绝发布延后至前一轮清理之后。这类通道进入失败状态并保留到 driver reset，后续 replay 继续拒绝。驱动通信本身失败时无法保证拒绝地址送达，保留内存避免悬空访问。

本地检查位于 `tests/secure_dma_host`，覆盖真实 Host 协议、执行器、内存适配及 Engine；Driver、Dispatch 和外部设备调度由测试替身模拟。包括不同卡、同卡不同 Context、多流等待、H2D 源读取时序、D2H 完成语义、两方向连续 replay、缓存容量/预算、分配和提交故障、关闭及延迟拒绝。新旧协议均回归；扫描 1 B～65537 B、0/4/16/64 KiB 阈值、错误配置和显式多 chunk。

若相邻 `aicpu` 仓存在，本套件还编译 `small_pair`：真实 SmallHostProgress 与真实设备状态机在一致内存夹具中完成 128 次双向 eager/graph 传输，使用 4 个并发密钥并覆盖非对齐业务地址和尾长。该配对测试的共享 crypto 符号使用 Runtime OpenSSL；AICPU 独立套件编译实际导出入口及 ARM AES 后端，并检查缺失密钥绑定、错误槽、Abort、STOPPED 后立即撤销共享页访问权限。另用跨后端向量核对 OpenSSL 与 ARM 密文一致性。

```bash
cmake -S tests/secure_dma_host -B /tmp/secure-dma-host
cmake --build /tmp/secure-dma-host -j4
ctest --test-dir /tmp/secure-dma-host --output-on-failure
# 可加 -DSECURE_DMA_UBSAN=ON；配对仓位置可用 -DAICPU_SOURCE_DIR=/path/to/aicpu 指定。
```

C++14 `-Wall -Wextra -Werror`、UBSan、AICPU 宿主测试均为本地检查，不等于完整 Linux/CANN 构建或真机验证。ASan 在当前 macOS 环境启动阶段卡住，未计为通过。

真机对比应使用相同二进制构建参数、密钥与日志级别，扫描业务尺寸与冷/暖请求，记录真实 chunkCount、API 提交耗时和完成 p50 / p95 / p99。优先比较 D2H，再检查 H2D；加入两卡并行、同卡多 Context、关闭一个 Context 后其余继续工作，以及 graph replay。性能收益尚未测得。
