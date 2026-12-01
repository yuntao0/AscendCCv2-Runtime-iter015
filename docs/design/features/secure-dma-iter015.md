# iter015：以 eager 小包为优先的三路径实现

从 iter014 双仓提交 `9b9efba50` / `7fd3986` 修正；007 `7c2f7f282` / `5967dee` 是 eager 小包的时序基准。完整实施证据及待测项见 [iter015 报告](../../reports/secure-dma/iter-015.md)。

## 路径与 ABI

| 模式 | Host | Device 描述符 | fast / profile 官方入口 |
|---|---|---|---|
| eager 小包，sync/async | EagerSmallQueue / Request | ES15 `EagerSmallDescriptor` | SecureDmaSmallEager / SecureDmaSmallEagerProfile |
| 图小包 | SmallGraphQueue / Request | GS15 `SmallGraphDescriptor` | SecureDmaSmallGraph / SecureDmaSmallGraphProfile |
| 大包，eager/graph | LargeCopyQueue / Request | LG15 `LargeCopyDescriptor` | SecureDmaLarge / SecureDmaLargeProfile |

三个独立 struct 均128B、64B对齐，完成字位于64B。magic分别为 `0x45533135`、`0x47533135`、`0x4c473135`。每个 Device 入口先检查自己的 magic，不读取其他协议的字段。图小包与大包保留014字段布局，但其类型、存储、帧解释器、算子各自独立；只共用密码、密钥、Driver、屏障、HostCompletion和框架参数适配。

六个导出随同一 AICPU 库及 op-info 配套部署。Context冻结 `ASCEND_SECURE_DMA_OPERATOR=fast|profile` 后为三类入口选同一诊断版本；side-load只加载一次，注册三个独立句柄。builtin/side-load使用相同名字和16B `scc_dma_args` 属性（anchor及保留零）。没有旧SecureDma导出或错误后的其他路径回退。

## eager 小包的实际顺序

载荷恰为40B CTR1头加L字节密文，不增加图轮次、tag、24B帧前缀和64B载荷补齐。128B描述符自身的cache line留白沿用007，不能和载荷补齐混为一谈。低32位EMPTY=0/FULL=1，高32位有符号结果。

H2D：每笔一次Host/Device分配和初始化 → 一个完整Host job与HostTicket → API流中ValueWait(FULL)及专用算子；Host等待前序Host访问、生成nonce并加密 → 上传CTR1 → 单独发布FULL → MarkHostAccessReady；Device解密后最后发布Pack(EMPTY,result)；Host读取合并完成字，结束并释放。

D2H：初始化EMPTY及一次性新nonce → 一个完整job → ValueWait(EMPTY)及专用算子直接允许Device生产，不等Host READY；Host等待前序Host访问、读取Pack(FULL,result)、下载CTR1并解密交付 → 沿用007归还EMPTY → 释放及完成ticket。

正常仅一次完成读取时，双向各4次Driver同步搬运（含初始化）。轮询次数由实际时序决定，不能把该计数当硬件延迟结论。eager对象不继承CaptureResource，不保存graph/round/tag/AB状态；默认错误日志级别下不构造整套图/大包诊断信息。

## 图、大包与生命周期

图小包保留014的BLOCKED/READY/COMPLETE、tag/round、64B对齐帧、变输入与跨replay nonce推进；只接受CaptureModel，捕获时分配，回放前激活，图销毁时凭真实Device停止证明释放。

大包保留014单层分片、2个Device槽、4个Host缓冲、计算/mover分工及每片ValueWait+算子。eager/graph生命周期仍在LargeCopyRequest中分别管理，没有增加整笔算子内部循环或第二层分片。

三队列共有的提交顺序锁属于Engine，在队列前声明以保证引用存活；两个小包Queue内部取得它，Large在Engine调用外层取得。Large的短注册/取消锁独立，Shutdown先关闭Large再关闭两个小包。eager沿用一层队列准入锁及一层请求Host访问锁，没有新增worker、自旋、绑核、优先级或请求线程。

H2D部分提交失败时写abortStatus并尽力发布FULL解除已接受的等待；D2H取消不新增前置握手。Host取消锁完成业务访问栅栏；没有Device退休证明的分配隔离至reset，超时不授权释放。D2H的Stream/Event成功以Host明文交付为准。

## 几何、配置与公开接口

T为本Context冻结的同步/异步阈值，M为实际原生上限：

- eager小包上限 `min(T,M−40)`，wire=`L+40`。
- 图小包上限 `min(T,M−64)`，wire=`align_up(L+64,64)`。
- 超过本模式小包上限的完整请求进入Large，片长按`min(T,M−64)`向下64B对齐，不足64保留正值。

AsyncCopyRoute在Prepare冻结CopyMode，预检与实际提交调用同一几何。Prepare后捕获状态若变化，两个变化方向均在提交前明确拒绝，不跨模式重新解释几何、分配资源或下发任务。Engine按选定入口/显式CaptureModel确定模式，不以实时stream标志改走另一协议。原生异步H2D/D2H在UB开/关下的256/64MiB上限、同步256MiB预算保持；安全入口位于原生切片循环前。

沿用014配置：`ASCEND_SECURE_MEMCPY`、`ASCEND_SECURE_MEMCPY_KEY`；`ASCEND_SECURE_MEMCPY_{SYNC,ASYNC}_MAX_BYTES`默认各16MiB、严格十进制1..268435456；旧`ASCEND_SECURE_MEMCPY_MAX_BYTES`存在即拒绝。`ASCEND_SECURE_DMA_WORKERS`仍控制每Device计算worker（默认2）及独立固定1个mover；`ASCEND_SECURE_DMA_LOG`默认error；`SECURE_AICPU_SO_PATH`可选side-load。

覆盖014现有sync/Ex、async普通/David、DEFAULT/EX、连续2D、batch、HostTask和RT/ACL/RTS入口。pageable异步前置转同步保持；同步接口仍默认流前/后Synchronize。H2H/D2D原生、UVM/跨步2D及原不支持图形态的拒绝边界保持。

## 验证边界

014行为RED及对应015 GREEN、三协议交叉拒绝、生命周期和入口回归已记录于报告。用户要求后续不在本机测试；之后的代码审查和交付准备不执行测试。完整Linux/CANN产品构建、配套安装身份、真实DMA可见性及007/014/015 TPOT仍待测试环境验收，不声称性能已恢复。
