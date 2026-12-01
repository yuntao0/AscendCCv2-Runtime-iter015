# iter015 纠偏实施记录

日期：2026-10-26。状态：015代码清理已提交；本轮仅静态审查，未编译/运行测试，目标环境验收pending。

## 起点与范围

Runtime `9b9efba505eac2b99ca299238badd14fadc20bfb`，AICPU `7fd3986`，配套分支均为 `codex/iter015-corrective`。工作树位于工程 `.worktrees/iter015-{runtime,aicpu}`；014产品源码不改，acceptance只读。

执行设计：[纠偏设计](../../superpowers/specs/2026-10-26-iter015-corrective-design.md)。用户批准实施；优先恢复007 eager小包时序，仅合并载荷/nonce与完成/结果的搬运。图小包和大包使用独立描述符、设备读取器及官方导出。

## 未修改014的主机基线

macOS arm64，Apple clang，Python3.13；CMake/CTest 4.4.4 安装在 `/tmp/ascend-iter015-tools/cmake/data/bin`；OpenSSL `/opt/homebrew/opt/openssl@3`。运行015工作树上的原014源码。

| 套件 | 结果 | 日志 |
|---|---|---|
| Runtime Debug | 21/21 | `/tmp/ascend-iter015/runtime-debug-baseline.log` |
| Runtime UBSan | 21/21 | `/tmp/ascend-iter015/runtime-ubsan-baseline.log` |
| AICPU Debug，Werror，CTR differential | 5/5 | `/tmp/ascend-iter015/aicpu-debug-baseline.log` |
| AICPU UBSan，Werror，CTR differential | 5/5 | `/tmp/ascend-iter015/aicpu-ubsan-baseline.log` |

四套配置、构建与CTest均返回0。UBSan独立构建。完整命令见实现方案。

## 真机验收

Linux/CANN产品构建、部署二进制身份、真实DMA可见性、007/014/015 eager小包微基准与相同保护范围下的TPOT均待验证。主机桩测试只能证明协议行为和宿主逻辑，不能证明性能修复。

## Task 1：eager Device闭环

新增真实官方入口测试在缺少eager协议头时构建失败（`task1-red.log`），实现后AICPU Debug/UBSan各6/6通过。覆盖双向精确CTR1载荷、错误阶段/布局/密钥、部分密码失败、保护尾页与完成后立即撤销请求页。新增`ES15`128B描述符并与Runtime逐字节镜像；设备完成是最后一次请求内存访问。临时014入口只供尚未迁移图/大包，最终删除。配套AICPU提交见该仓当前历史。

## Task 2：eager Host闭环

014 Engine + 014真实读取器的行为RED：`task2-red.log` 中 wire 与 d2h-start 两项均失败；同一fixture接入新路径后转绿。Runtime Debug/UBSan各24/24（`task2-runtime-{debug,ubsan}.log`）。正常每笔一次Host/Device分配、一次初始化、一对ValueWait/独立eager算子；H2D无nonce镜像，D2H无前置控制写，交付后保留EMPTY。完成读取包含正/负错误，不会因精确64位比较而挂住。

保留007前序Host依赖、Event交付尾部、部分提交取消栅栏与未证明Device分配隔离。新eager对象不继承CaptureResource，直接排一个完整ProgressTask；不保存图、轮次或分片状态。共有提交锁已移到Engine，所有队列借用同一顺序保护。旧014算子只在未迁移图/大包中显式使用，Task 3移除。

## Task 3：三协议、六导出隔离

新增GS15 SmallGraphDescriptor和LG15 LargeCopyDescriptor，各128B/64B对齐；与Runtime逐字节镜像。图小包只接收CaptureModel，保留轮次/回放与安全销毁；大包保留两Device槽、四Host缓冲及每片ValueWait+算子。分别持有存储和帧解释器，small_graph/large命名空间隔离。Dispatch显式OperatorKind，单次加载二进制、注册三个当前版本句柄，没有旧导出失败回退。

交叉协议测试先因缺少独立GS15协议/入口失败（`task3-red.log`）；实现后六导出对角线成功，非对角线在第二cache line不可访问、业务字段为无效地址时拒绝。缺少弱key绑定的六个入口均NO_KEY，fast只有错误日志。Runtime配对测试验证实际选中的三种算子。`task3-final-*`四套全部通过：Runtime Debug/UBSan各25/25；AICPU各7/7。014旧文件已无产品编译入口，Task 5删除源文件。

## Task 4：模式几何

`task4-red.log`在修正前出现12项行为失败：eager预检与192B原生上限的实际路由仍扣64B。修正后eager小包B=min(T,M−40)，图B=min(T,M−64)，大包单独取64B向下对齐的片长（不足64保留正值）。AsyncCopyRoute在Prepare冻结CopyMode，CheckSize与最终提交共用相同几何；固定模式回归已通过。

Runtime Debug/UBSan各26/26（`task4-final-*`），覆盖64/256MiB原生界限及1/63/64/65阈值。API真实函数体套件继续验证sync/Ex、async普通/David、DEFAULT/EX、连续2D、batch首错、HostTask与原生边界。未改pageable前置转同步，也未移除同步默认流前后等待。

## Task 5：热路径与旧协议清理

eager小包在Engine中先分流；默认error日志下只构造EagerSmallLogContext六项标量，不准备图/大包的完整日志上下文。Host请求只排一个完整ProgressTask；沿用007队列准入/请求Host访问两种锁，没有新增worker或请求线程。旧WholeCopy协议、存储、帧、Host模块和AICPU注册已删除；ValueWait下发独立为secure_dma_wait_dispatch.cc。

用户要求“不在本机进行测试”之前，最后完整验证为`task5-final-*`：Runtime Debug/UBSan各26/26，AICPU各7/7。随后不继续本机测试。六份跨仓协议/帧头逐字节相同；六个fast控制对象无clock_gettime/ProfileStage未解析符号；四份Runtime产品源清单各15项且全部存在。这些是主机与静态证据，不是CANN产品构建或真机结论。

完整源代码说明见 [iter015设计实现](../../design/features/secure-dma-iter015.md)。独立审查结果见 [审查记录](iter-015-review.md)。

## Task 6：交付准备，设备验收pending

遵从用户后续不在本机测试的要求，未继续执行测试或尝试接入测试设备。已准备公开ACL的`tests/secure_dma_device/iter015_memcpy_probe.cc`及独立CMake/README，支持pinned/pageable、sync/async、长度/样本/预热、原始延迟CSV及最终数据校验；新增探针未编译或执行。只计量公开接口到Host交付的总延迟，不冒充Driver/poll或Host/Device阶段分解。

acceptance保持只读。其2x脚本要求Ascend950及device.env；旧bench仍依赖ASCEND_SECURE_DMA_CHUNK和DONE/SHIP拟合，不可直接作为015阶段证据。完整Linux/CANN产品构建、部署身份、真实DMA可见性、图/大包设备回归及TPOT全部pending。用户没有提供新测试环境，不在本轮编造数据或以主机测试替代。

## 独立审查与最后收尾

一次整分支只读审查覆盖双仓，未运行测试/构建/设备操作。发现1项Important：AsyncCopyRoute冻结eager后，Engine仍可能因实时capture标志改变而改用graph几何；已有用例仅覆盖相反方向。现修正为提交前统一检查状态变化，两个方向均明确拒绝；Engine按已选入口/显式CaptureModel决定几何，不再由实时标志切换协议。补充双向无分配、无资源、无native提交的回归源码。

**该收尾改动及新增回归按用户要求未在本机执行。** 前述26/26与7/7是收尾前证据，不能标为最终HEAD重新通过。设备探针亦未编译/执行。无Critical或需另列Minor；实际CANN、硬件一致性/退休、TPOT及探针目标构建均保持pending。

## 交付位置

双仓分支均为`codex/iter015-corrective`。Runtime工作树`/Users/zhuhuifeng/Projects/AscendCCv2/.worktrees/iter015-runtime`，AICPU工作树`/Users/zhuhuifeng/Projects/AscendCCv2/.worktrees/iter015-aicpu`；代码清理后的产品源码提交分别为`d731b1780`、`3a15251`，之后仅完善交付文档。014工作树及acceptance产品文件未改。未推送、合并或部署。

## 代码清理复核（用户要求015保持干净）

配套清理提交：Runtime `d731b1780`、AICPU `3a15251`。

- 清除活动产品代码中的WholeCopy字段/日志/说明残留；图资源去掉未被执行器使用的ProgressTask继承和Waiting，回放Round任务与CaptureModel强引用、取消及退休合同保留。
- 去掉已由Engine入口约束排除的重复图/大包分支；诊断模式按已选model确定。派发器删除单算子时代的局部占位，三项缓存统一计数并以static_assert核对名字表。
- 配对fixture删除始终开启的REAL_DEVICE过渡宏与默认算子参数，三个读取器显式选择；手工调用和eager/graph类型解释各自明确。更新Host测试、六个官方导出及op-info说明。
- eager Host/Device业务代码、六份协议/帧头、AES/CTR、执行器和HostCompletion未改。没有增加eager状态、等待或worker。

静态核对：6份跨仓协议/帧镜像逐字节一致；四份Runtime产品清单各15个源文件全部存在；六名字在导出声明、wrapper、JSON/INI一致；活动产品代码迁移标识0；git diff --check通过，保留原API/model文件CRLF。

另一次独立只读审查只覆盖本次清理及直接调用链，Critical/Important/Minor均0。特别核对SmallGraph对象寿命、C++14 kOperatorCount用法以及所有配对CMake/Execute调用点，无需追加修正。**遵从用户要求，本轮没有编译、执行测试/探针或接入设备；旧通过数不覆盖当前HEAD。**
