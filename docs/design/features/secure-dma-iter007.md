# iter-007：固定专用缓冲、STARS 等待与独立 Host 处理

更新：2026-09-09。用户批准本轮将双向传输统一为固定缓冲协议，暂不考虑分段。Runtime 与 AICPU 均在原仓 `iter-007` 开发；设备密码算法保留 iter-004 四路 AES，不引入 iter-005。同一张图不重叠 replay。

## 两个设备节点

每个请求/图节点独占 Host 和 Device 密文槽，状态字初始均为 EMPTY。

```text
H2D Host：等待本节点可用 → 读取已就绪输入 → OpenSSL CTR → 搬运密文及元数据 → 发布 FULL
H2D 流：  前序任务 → ValueWait(FULL) → 解密算子（尾部发布 EMPTY）→ 后序任务

D2H 流：  前序任务 → ValueWait(EMPTY) → 加密算子（尾部发布 FULL）→ 后序任务
D2H Host：观察 FULL → 取回密文 → OpenSSL CTR → 写入目标明文 → 归还 EMPTY
```

Host 由 Runtime 独立推进，不由流上回调启动。ValueWait 使用 Runtime 已有 David/STARS 条件任务；等待期间不发射 AICPU 解密/加密任务。加解密算子内部不轮询，也不等待 Host ACK。状态发布并入算子尾部，设备侧每笔只有一个 ValueWait 和一个 SecureDma 算子；Host 仍有跨界拷贝与状态读取成本。

Host 传输使用安全路由之下的 Driver transport，完成密文搬运和元数据写入后，单独发布 64-bit FULL。不能把“已发起 DMA”当成数据可读，也不依赖同一 packet 中 flag 所处的位置来推断写入先后。

状态字位于 `Driver::DevMemAlloc(..., RT_MEMORY_HBM, ...)` 分配的 Device HBM；EMPTY/FULL 是同一 `uint64_t state` 的两个值，并非两份状态内存。Host 暂存区由 `HostMemAlloc` 另行分配。Host 经内部 `Driver::MemCopySync` 读写 HBM 状态，STARS 等待该 HBM 地址，AICPU 在算子尾写回；这里不使用 BAR 或普通 Host 指针作为 ValueWait 目标。

## SDF1 与 CTR1

新 `FixedControlBlock` 使用 SDF1 magic `0x53444631`，128 B，64 B 对齐。前 64 B 为地址、方向、全量长度、状态结果和 nonce；第二条 64 B cache line 保存 64-bit EMPTY/FULL 状态。设备/Host 协议头逐字节镜像。密文继续使用 `40 B CTR1 头 + L B 数据`。

单次传输使用完整密文槽，不依据 SmallCopy 阈值或 planner 的 chunkCount 拆分。协议长度范围受 CTR1 的 32-bit 长度字段限制；分配、地址与长度计算仍做溢出检查。

H2D 每轮使用新的随机 nonce，并验证 descriptor 与 slot nonce 一致。D2H 在固定节点初始化时随机化 nonce，此后由设备独占地按 96-bit 大端整数递增；溢出前拒绝加密。Host 从 CTR1 slot 读取本轮实际 nonce。每次 Seal 仍从该 nonce 的第 0 个 CTR block 开始，iter-004 AES 数据面不变。

## 资源与 replay

| 场景 | 分配与所有权 |
| --- | --- |
| eager | 提交前为每笔请求分配一对专用缓冲，完成后回收 |
| graph | capture 为每个 copy 节点分配；地址冻结，replay 不再申请 Host/Device packet |
| 多卡、多 Context、多图 | 缓冲和轮次状态独立；密钥属于 Context |

图启动接口激活本轮 Host 工作，设备图仍按自己的依赖运行。EMPTY/FULL 完整交接使每轮可以使用相同 ValueWait 比较常量；不需要修改已捕获 SQE 的阈值。上一轮 Host 工作未完成时，节点不能接收新一轮。

稳定入口是 `CaptureModel::ExecuteCommon()`：每轮在 `Model::Execute()` / `Model::ExecuteAsync()` 前逐个调用固定资源的 `Activate(executionStream)`，再交给按 Device 共享的独立 worker。H2D worker 准备输入，D2H worker 等待 FULL；不由设备通知或图中 callback 启动。这个入口证明一轮 replay 即将开始，不自动证明任意 Host 生产者已完成；普通输入仍要求在启动前准备好。

提前处理依赖于本轮 Host 数据已就绪。对流上 Host 生产者、D2H 后继 Host 消费者和条件图，需要保留真实依赖或在执行前明确拒绝不支持的组合，不能仅凭地址稳定就提前读取。当前固定路径支持 David online Host，graph 要求 software SQ 且只有一条捕获流。包含捕获 Event、应用 Host 回调、条件分支或循环的图明确拒绝，避免把未执行节点作为无条件 Host 工作启动。eager 的普通 Event 依赖可以传递；记录过应用 Host 回调或外部 IPC 生产者的流，不接受后续固定 H2D，需关闭本路径或使用新的流。IPC Event 不能携带本进程的 Host 完成记录，相关边界明确拒绝。具体结果记录在 [迭代报告](../../reports/secure-dma/iter-007.md)。

## Host 完成语义

D2H 的设备加密完成只表示密文可被 Host 取回。Runtime 对外完成必须同时覆盖 Host 解密和目标缓冲写入。

Event 的接入用于保持这些外部完成语义和跨流数据依赖，不是新增的固定缓冲握手；每个固定拷贝节点仍只提交 ValueWait + SecureDma。

Host 访问就绪与对外完成使用不同状态：H2D 搬完密文/元数据并发布 FULL 后，Host 已完成对本轮输入的访问，允许下一笔 H2D 提前准备；其对外完成仍等待设备解密归还 EMPTY。D2H 的 Host 就绪则必须等明文交付后才成立。两种状态沿同一组不可变 Stream/Event 依赖传播，因此既不会把连续 H2D 串到前一笔设备完成之后，也不会越过前序 D2H 的 Host 写入。这里增加的是 Host 软件完成状态，不增加设备节点或控制传输。

- Stream 同步与查询包含本次调用对应的 Host 完成范围。
- Event 记录保存此前请求的完成范围；查询旧 Event 不应被后续无关请求拖住。跨流等待把此范围作为异步依赖传递，Host 完成使用条件变量唤醒。
- Event 快照同时冻结 Host 生产者来源，跨流和多跳等待继承该标记，不能通过 Event 绕过提前读取限制。成功的依赖不再创建完成链节点；保留未完成/失败依赖及外部仍持有的旧快照。
- Graph replay 的 Host 完成属于实际执行流；新一轮不得覆盖仍在消费的旧轮缓冲。
- Context/图/流关闭停止 Host 工作后才能释放内存；设备停止未被证实时保留可能仍被引用的 packet。

运行错误传给完成记录，失败节点不继续复用。部分任务已经提交后的错误不会改走明文，也不会再提交一笔旧协议拷贝。Host 失败应释放已提交 H2D wait 到一个带错误的 descriptor，使算子可以退出；不能发布旧轮有效数据。

## 迭代边界

本轮只改变固定资源下的生产/消费控制路径。没有预生成密钥流，没有 ParallelFor，没有批量合并，也不改 acceptance 或真机安装。原 2026-09-08 的小 H2D 回调/DMA 方案保留于 Git `4f299905` 历史，并作为关闭新路径后的旧实现对照。

固定预留把成本移到建立节点时，并不免除内存：Host/Device 密文数据各约 L B，另有 CTR1 头、SDF1 控制块、分配对齐和 Runtime 对象。eager 每笔分配和独立 Host worker 排队仍可能影响延迟；本地正确性测试不能推出 graph ITL 收益。
