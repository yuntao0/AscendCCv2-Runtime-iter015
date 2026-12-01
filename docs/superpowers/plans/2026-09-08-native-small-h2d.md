# iter-007 实施记录：专用缓冲与原生流序

本记录整理本轮已确认的设计、实现顺序和收口检查；不是另一条待执行功能线。

**用户约束：** 每 iter 只做一个点；小 H2D 的专用缓冲 + 原生流序；图节点 capture 预分配、地址跨 replay 稳定；同图不重叠 replay，多图/卡/Context 独立。沿用 iter-004 AES + iter-006 SmallCopy，不改预计算或 nonce。

**仓库：** 原 Runtime 仓 `iter-007`，推送 `private`；AICPU `iter-006` 不改；不更新 acceptance。

- [x] 核对 David 普通 H2D 保存 pinned 地址及阻塞回调 Notify gate。
- [x] 先写 native eager/graph 顺序和预分配断言，观察旧路径失败。
- [x] 实现一对私有 packet、完整 DMA 分段、单一解密算子、原生退休。
- [x] capture 独立节点持有 packet，fresh nonce/数据；正常释放和未知停止保留。
- [x] 补 Notify 从非阻塞订阅升级、两张所有权表一致。
- [x] 根图在计数清零前递归传递停止判据，覆盖同步/异步执行错误和恢复。
- [x] 验证阈值外/平台/显式 chunk/开关回旧安全路径，多图与多 Context/key 隔离。
- [x] 独立代码审查并修复真实产品路径的编译及错误恢复问题。
- [x] 最终格式、普通与 UBSan 各 22/22、四套构建源表及文档链接检查通过。
- 交付：本记录随实现提交至原 Runtime 仓 `iter-007`，仅推送 `private`。

说明与证据：[设计](../../design/features/secure-dma-iter007.md)、[报告](../../reports/secure-dma/iter-007.md)。完整产品构建与真机性能由后续设备报告确认，不以 Host fixture 代替。
