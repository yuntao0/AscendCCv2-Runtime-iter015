# iter015 纠偏实现方案

> **For agentic workers:** REQUIRED SUB-SKILL: use superpowers:executing-plans for native execution, or superpowers:subagent-driven-development only if the user selects that execution method. Execute the checked steps below; do not infer permission to implement from the existence of this plan.

**Goal:** 从014生成015，优先恢复007的eager小包执行语义和性能，保留大包分片与同步接口覆盖，剥离共用协议带来的额外处理。

**Architecture:** 独立EagerSmall、SmallGraph、Large三类描述符、Host执行模块和业务设备算子。eager小包使用007式EMPTY/FULL、单次独占缓冲和40B CTR1载荷，只合并nonce上传与完成结果读取。图和大包首版保留014各自的成熟机制并隔离；不为追求共用改变eager路径。

**Tech Stack:** Runtime C++14；AICPU C++17；现有CMake/CTest、OpenSSL、ARM四路AES-CTR；Debug及UBSan主机验证，独立真机性能验证。

**Spec:** [iter015纠偏设计](../specs/2026-10-26-iter015-corrective-design.md)。设计中的字段布局、时序和工程选择是本计划的输入；执行前应与用户审阅后的版本一致。

## Global Constraints

- 原始提交：Runtime `9b9efba50`，AICPU `7fd3986`；007比较基线：Runtime `7c2f7f282`、AICPU `5967dee`。
- **eager小包是首要性能验收对象**。大小包描述符/设备算子必须分离；eager/graph可以不同，不强制四套实现。
- 不增加eager小包round/tag、新24B前缀、载荷补零、D2H前置READY或AB状态；不删除007原有必要依赖、Nonce、错误、完成与退休证明。
- H2D上传载荷后独立发布FULL；D2H初始EMPTY直接允许Device生产，Host交付后仍归还EMPTY；完成结果并入8B状态字。
- 本版保留014的同步默认流前后等待、graph限制、large逐片任务、Host worker/准入策略，作为明确工程选择；不新增stream池、自旋、绑核或优先级策略。
- 不改变AES算法或密钥接入；安全开启失败不改走明文/旧协议/其他算子。
- 不改acceptance；仅修改Runtime/AICPU。所有中间件在工程或/tmp，不在Vault。产品文件保留原CRLF。
- Runtime/AICPU必须配对部署；完整CANN构建、真机正确性与性能不能用主机桩测试替代。
- 仅在用户要求执行后创建015工作树和修改产品代码；当前交付只有方案文档。

## Review Focus

1. **D2H仍被Host启动门槛卡住**：暂停worker首个Driver访问，真实Device读取器仍能完成eager小包生产；014应先行为失败。
2. **打包错误导致失败永远等不到完成**：低32位判终态、高32位判结果；正/负非零错误都可结束，且不交付明文。
3. **跨路径误投递或Host桩掩盖了错误**：真实三个Device读取器交叉拒绝；fake_dispatch不再硬编码READY=1和唯一WholeCopy读取器。
4. **拆队列后HostTicket和原生任务乱序**：保留同流跨大小包准入顺序及取消合同，测试Event依赖、同流竞争与有限提交队列。
5. **去掉帧头后尺寸预检与实际提交不一致**：eager L+40、graph/large align_up(L+64,64)分别验证，覆盖M−64、M−40、T及尾片，保护尾页不越界。

## 工作目录和通用验证命令

执行阶段使用：

```bash
ITER015_R=/Users/zhuhuifeng/Projects/AscendCCv2/.worktrees/iter015-runtime
ITER015_A=/Users/zhuhuifeng/Projects/AscendCCv2/.worktrees/iter015-aicpu
ITER015_B=/tmp/ascend-iter015
ITER015_OPENSSL=/opt/homebrew/opt/openssl@3
```

以下文件清单的`R/`、`A/`分别指上述Runtime/AICPU根目录。两个新工作树都使用分支`codex/iter015-corrective`。先检查重名工作树和分支，有已有工作则复用/报告，不能reset覆盖。

为缩短精确文件路径，另定义`RH=R/src/runtime/core/inc/memory/secure_dma`、`RS=R/src/runtime/core/src/memory/secure_dma`、`AD=A/ms_kernels/src/secure_dma`、`AK=A/ms_kernels/src`。这些只是本文件路径别名，不是新增目录。

当前规划时shell可见clang++和OpenSSL根目录，**未在PATH找到cmake/ctest**。执行准备时定位既有工程工具或补齐构建环境，不把历史`/tmp/ascend-iter014-tools`视作仍可用；此项是工具准备，不是产品测试失败。

准备完成后的Runtime Debug命令：

```bash
cmake -S "$ITER015_R/tests/secure_dma_host" -B "$ITER015_B/runtime-debug" \
  -DCMAKE_BUILD_TYPE=Debug -DOPENSSL_ROOT_DIR="$ITER015_OPENSSL" \
  -DAICPU_SOURCE_DIR="$ITER015_A"
cmake --build "$ITER015_B/runtime-debug" -j4
ctest --test-dir "$ITER015_B/runtime-debug" --output-on-failure
```

Runtime UBSan使用独立`runtime-ubsan`目录并加`-DSECURE_DMA_UBSAN=ON`。

AICPU Debug命令：

```bash
cmake -S "$ITER015_A" -B "$ITER015_B/aicpu-debug" \
  -DCMAKE_BUILD_TYPE=Debug -DSECURE_DMA_CTR_DIFFERENTIAL_TESTS=ON \
  -DOPENSSL_ROOT_DIR="$ITER015_OPENSSL" -DCMAKE_CXX_FLAGS="-Werror"
cmake --build "$ITER015_B/aicpu-debug" -j4
ctest --test-dir "$ITER015_B/aicpu-debug" --output-on-failure
```

AICPU UBSan使用独立目录，CXX flags加`-fsanitize=undefined -fno-sanitize-recover=all`。四份构建日志、测试输出及实际测试数在工程外部build目录保存；检查进程退出码和CTest失败数，不只grep PASSED。

## Task 0：固定015起点及014基线

**Files:** 两仓新工作树；复制本设计与计划到015 Runtime的相同docs路径；基线记录放`R/docs/reports/secure-dma/iter-015.md`。

**Interfaces:** 输入两个014提交；输出可追溯的双仓015工作树及未修改基线结果。

- [x] **Step 1:** 检查两个014工作树状态，记录提交与已有改动。确认只有本轮新增方案文档，不把它们误当产品代码变更。
- [x] **Step 2:** 从精确提交创建两个015工作树，不复制014任何未确认产品改动；保留014及007不变。

```bash
git -C /Users/zhuhuifeng/Projects/AscendCCv2/runtime worktree add \
  -b codex/iter015-corrective "$ITER015_R" 9b9efba50
git -C /Users/zhuhuifeng/Projects/AscendCCv2/aicpu worktree add \
  -b codex/iter015-corrective "$ITER015_A" 7fd3986
```
- [x] **Step 3:** 准备cmake/ctest，使用015路径上的未改014源码运行四套主机基线；失败先查环境或原有失败，不开始重构掩盖。
- [x] **Step 4:** 把设计/计划复制到015文档路径；在iter-015报告记录起点、工具、基线、后续真机项pending。

## Task 1：独立eager小包Device协议与算子

**Create:**
- `R/src/runtime/core/inc/memory/secure_dma/secure_dma_small_eager_protocol.h`
- `A/ms_kernels/src/secure_dma/secure_dma_small_eager_protocol.h`，与上面逐字节镜像
- `A/ms_kernels/src/secure_dma/secure_dma_small_eager_device.h`
- `A/ms_kernels/src/secure_dma/secure_dma_small_eager_device.inc`
- `A/ms_kernels/src/secure_dma/secure_dma_small_eager_device.cc`及`secure_dma_small_eager_profile_device.cc`
- `A/ms_kernels/src/secure_dma_small_eager_kernels.cc`及`secure_dma_small_eager_profile_kernels.cc`
- `A/test/test_secure_dma_small_eager_operator.cc`

**Modify:** AICPU `CMakeLists.txt`、`ms_kernels/secure_dma_v2.cmake`、`ms_kernels/inc/secure_dma.h`、`op_info_cfg/aicpu_kernel/secure_dma.json`与`.ini`；必要时提取纯参数解析/状态映射辅助，不能变成共用协议读取器。

**Interfaces:**
- `struct alignas(64) EagerSmallDescriptor`，精确布局见设计§4.1。
- `PackSmallCompletion(uint32_t phase,int32_t status)`、`SmallPhase(uint64_t)`、`SmallStatus(uint64_t)`，H2D完成EMPTY、D2H完成FULL。
- `int32_t RunSmallEagerDeviceSide(uint64_t anchor)`及profile版本。
- 官方导出`uint32_t SecureDmaSmallEager(void*)`及`SecureDmaSmallEagerProfile(void*)`，16B scc_dma_args ABI与原框架相同。

- [x] **Step 1:** 写真实导出测试，断言128B/64B对齐/状态偏移64；1/15/16/17/63/64/65B双向CTR1 roundtrip；初始EMPTY的D2H直接完成；H2D仅在FULL时执行（等待发生在流ValueWait，算子内部不轮询）；payload恰L+40；错误布局不取key、不碰业务输出。对错误编解码断言：

```cpp
Check(SmallPhase(PackSmallCompletion(kSmallFull, -7)) == kSmallFull, "phase survives error");
Check(SmallStatus(PackSmallCompletion(kSmallFull, -7)) == -7, "negative result survives");
Check(SmallStatus(PackSmallCompletion(kSmallEmpty, 23)) == 23, "positive result survives");
```

- [x] **Step 2:** 在未实现新入口时运行新增目标，确认失败是缺少协议/符号；随后实现并配对真实CTR后端。测试调用不能藏在可能被NDEBUG删掉的assert里。
- [x] **Step 3:** 按007单次路径实现Device读取器，H2D从CTR1头取nonce，不增加描述符nonce镜像比对；D2H使用本请求新nonce，不引入round/分片信息。
- [x] **Step 4:** 终态是最后一次请求内存访问；fast编译去正常日志/计时，profile保持可诊断。加入受保护页撤销测试、缺key和部分密码失败用例。
- [x] **Step 5:** 运行新增AICPU目标及现有全套Debug/UBSan，确认旧路径迁移前仍可工作。暂保留014入口仅供尚未迁移的图/大包显式调用，不作为新eager失败回退。
- [x] **Step 6:** 按单一意图提交两仓协议与AICPU实现；记录配套提交，不推送。

## Task 2：eager小包Host闭环与行为失败回归

**Create:**
- `R/src/runtime/core/inc/memory/secure_dma/secure_dma_small_eager.h`
- `R/src/runtime/core/src/memory/secure_dma/secure_dma_small_eager.cc`
- `R/tests/secure_dma_host/test_small_eager_contract.cc`
- `R/tests/secure_dma_host/test_small_eager_pair.cc`

**Modify:** `RH/secure_dma_engine.h`、`RS/secure_dma_engine.cc`、`RH/secure_dma_runtime.h`、`RS/secure_dma_runtime.cc`、`RH/secure_dma_log.h`、`RS/secure_dma_log.cc`；`R/tests/secure_dma_host/{CMakeLists.txt,fake_dispatch.cc,stub/api.hpp,stub/drv/driver.hpp,test_whole_copy_pair.cc,test_unified_frame.cc}`。

**Interfaces:**
- `EagerSmallQueue(Driver*,uint32_t,const Key&,Dispatch&,ProgressExecutor&,std::mutex& submissionMutex)`；`rtError_t Copy(const TransferPlan&,Stream*,const EagerSmallLogContext&)`；`void Shutdown()`。Copy/Shutdown各自在入口取所借提交锁，不额外创建第二把请求列表锁。
- `EagerSmallLogContext`定义在small_eager头，字段仅`uint64_t serial,bytes; uint32_t device; uintptr_t context; int32_t stream; bool synchronous;`，没有graph/round/frame字段。必要Task诊断在日志开启时从这些标量构造，不能为此新增每请求分配。
- EagerSmallRequest仅为一次ProgressTask/生命周期对象，不继承CaptureResource；不出现round/model/replay/AB状态。
- Dispatch增`SubmitSmallEagerOperator(Stream*,uint64_t anchor)`；过渡期其他路径仍显式调用原014入口，Task 3删除该过渡入口。
- fake Driver保留实际DMA记录，识别ES15、GS15、LG15初始化，不能只按长度猜载荷。新增测试门闩可阻塞背景Host线程的首个Driver调用，阻塞位置必须在fake Driver全局mutex之外。

- [x] **Step 1:** 先用仍运行014 Engine/Device的fixture写并执行两个行为用例：`small_eager_contract wire`要求payload长度L+40；`small_eager_contract d2h-start`在worker首个Driver调用暂停时要求Device已产出密文。两项都必须在014上真实失败，不能靠改预期或新增字段名制造RED。
- [x] **Step 2:** 修正现有fake_dispatch的前提：ValueWait接受本次提交的0或1值；Device执行线程独立推进；读取器按实际选定算子调用。不能把所有请求硬编码解释为READY=1/WholeCopy。
- [x] **Step 3:** 从007 FixedRequest的业务顺序建立EagerSmallRequest，使用Task 1描述符。保留一Host/一Device分配、一个完整job、HostTicket、取消锁、超时与隔离；只做设计§4的传输合并。
- [x] **Step 4:** Engine优先识别非capture小包并直达新Queue；API线程提交专用ValueWait与算子，worker并行推进。新路径失败必须失败，不调用旧路径。
- [x] **Step 5:** 用真实Device读取器让两项行为回归转绿；补充每笔初始化一次、H2D无独立nonce上传、无独立status读、D2H无前置控制写且交付后归还EMPTY；动态断言一job、一对逻辑设备任务。
- [x] **Step 6:** 对前序D2H→H2D、Event跨流依赖、部分提交、Host/Device分配失败、取消期间业务页撤销、失败完成字运行配对回归；错误绝不写Host业务明文。
- [x] **Step 7:** 跑Runtime完整Debug/UBSan及AICPU四套相关目标，提交此闭环；报告中保留014 RED与015 GREEN证据。

## Task 3：隔离图小包、大包描述符和设备算子

**Create/rename:**
- `RH/secure_dma_small_graph.h`、`RS/secure_dma_small_graph.cc`、`RH/secure_dma_small_graph_protocol.h`、`RH/secure_dma_small_graph_storage.h`、`RH/secure_dma_small_graph_frame.h`
- `RH/secure_dma_large_protocol.h`、`RH/secure_dma_large_storage.h`、`RH/secure_dma_large_frame.h`
- `AD/secure_dma_small_graph_protocol.h`、`AD/secure_dma_large_protocol.h`及对应两个frame镜像头。
- `AD/secure_dma_small_graph_device.{h,cc,inc}`、`AD/secure_dma_small_graph_profile_device.cc`；`AD/secure_dma_large_device.{h,cc,inc}`、`AD/secure_dma_large_profile_device.cc`。
- `AK/secure_dma_small_graph_kernels.cc`、`AK/secure_dma_small_graph_profile_kernels.cc`、`AK/secure_dma_large_kernels.cc`、`AK/secure_dma_large_profile_kernels.cc`；可从旧`AK/secure_dma_kernels.inc`提取不识别协议的AICPU框架包装。
- `R/tests/secure_dma_host/test_protocol_separation.cc`，`A/test/test_secure_dma_protocol_separation.cc`

**Modify:** `RH/secure_dma_large_copy.h`、`RS/secure_dma_large_copy.cc`、Engine/Dispatch（Task 2文件）、`RH/secure_dma_capture_resource.h`、`R/src/runtime/feature/aclgraph/capture_model.cc`、两仓CMake及AICPU源/op-info清单、Host配对fixture与`R/tests/secure_dma_host/{test_graph_large_copy.cc,test_large_copy.cc,test_device_workers.cc}`。

**Interfaces:**
- SmallGraphQueue仅接受图捕获资源；`SmallGraphDescriptor` magic=0x47533135，结构和回放字段按设计§5。
- Engine在Queue成员之前声明协议无关`std::mutex submissionMutex_`，其引用传入EagerSmallQueue和SmallGraphQueue；两Queue在Copy/Shutdown内部取得。CopyLarge在调用LargeCopyQueue::Copy外取同一锁，替代旧wholeCopy_->LockSubmission。Large注册/取消仍用自身短锁，不在Shutdown取得此共有提交锁；Engine先关闭Large再关闭两个小包Queue。这样沿用原提交顺序和eager单层锁，而不让Large依赖EagerSmall类接口。
- LargeCopyQueue使用独立`LargeCopyDescriptor` magic=0x4c473135，不再引用SmallGraph或WholeCopy描述符。
- 两个frame头分别置于`small_graph`与`large`命名空间，保留014的Seal/Unseal参数合同，避免同一翻译单元包含时出现常量/辅助函数重定义；任何一个都不被eager小包包含。
- Dispatch最终使用`enum class OperatorKind { kSmallEager,kSmallGraph,kLarge };`；`SubmitOperator(Stream*,uint64_t,OperatorKind)`，由Host路由明确传入，不由Device解包猜路径。
- 六个固定导出名按设计§3，Context冻结fast/profile后选本类名字；builtin和side-load使用同一选择。

- [x] **Step 1:** 写三个读取器×三个描述符的交叉投递测试：仅对角线成功，其余在业务字段解析、key解析、输出写入前拒绝；先确认014共用读取器不能满足该合同。
- [x] **Step 2:** 从现WholeCopy迁出SmallGraph专用逻辑，保持014的捕获/激活/轮次/资源取消语义；删除该模块的eager分支。普通单次eager请求不得进入SmallGraphQueue。
- [x] **Step 3:** 给LargeCopy及其存储/帧/Device解释器使用独立类型；保留014单层分片、AB/四暂存、逐片设备任务、crypto/mover分工及eager/graph完成条件。
- [x] **Step 4:** 把通用CopyStorage拆成上述路径存储；可保留不认识协议的原始Driver分配释放辅助。不得以模板或别名将两个协议重新合成一个。
- [x] **Step 5:** Dispatch缓存本Context选中版本的三个算子句柄，Binary只装载一次、最后统一卸载。缺少任一要求的配套导出明确失败；不回退旧SecureDma或另一模式。
- [x] **Step 6:** 更新Kernel包装、注册名、JSON/INI、源清单；移除Task 1/2的旧014过渡入口。测试六个官方导出和真实Dispatch，不只测试内部函数。
- [x] **Step 7:** 跑图小包多轮变输入/nonce、图销毁、AB跨槽尾片/Host背压、图大包重叠拒绝、有限设备提交队列及错误取消；确认eager小包两项核心行为仍成立。
- [x] **Step 8:** 两仓完整Debug/UBSan通过后提交协议隔离。跨仓协议逐字节镜像，不把不配套半程提交当作可部署交付。

## Task 4：按模式几何统一全部入口与边界

**Files:** `RH/secure_dma_transfer.h`、`RS/secure_dma_transfer.cc`、`RH/secure_dma_engine.h`、`RS/secure_dma_engine.cc`、`RH/secure_dma_route.h`、`RS/secure_dma_route.cc`、`R/src/runtime/core/src/api_impl/api_impl{,_david}.cc`；`R/tests/secure_dma_host/{test_copy_limits.cc,test_copy_slicing.cc,test_secure_routes.cc,test_api_entries.cc,extract_copy_slicing.py,extract_api_entries.py}`及相关stubs。

**Interfaces:**
- `enum class CopyMode { kEager,kCapture };`
- `bool CalculateSmallCopyGeometry(uint64_t threshold,uint64_t nativeMaximum,CopyMode mode,CopyGeometry&)`，eager用40B，capture用64B对齐帧。
- `bool CalculateLargeCopyGeometry(uint64_t threshold,uint64_t nativeMaximum,CopyGeometry&)`，保留014分片算法。
- `Engine::CheckSize(length,synchronous,nativeMaximum,CopyMode)`和真正Copy决策调用同一小包几何函数；AsyncCopyRoute从原始stream冻结CopyMode。

- [x] **Step 1:** 写边界用例，M为64/256MiB，覆盖T±1、M−64±1、M−40±1、M、阈值1/63/64/65；明文长度与传输长度分别断言。巨大数据用虚拟边界/记录，不执行大量AES。
- [x] **Step 2:** eager小包接受到min(T,M−40)，capture小包接受到min(T,M−64)，其余整笔进LargeCopy；只允许一层逻辑分片，不能先被原生循环拆成多笔小请求。
- [x] **Step 3:** 逐入口核对并验证：sync/Ex、async普通/David、DEFAULT/EX、连续2D、batch、HostTask、RTS包装；所有模式路由到正确算子。
- [x] **Step 4:** 保留pageable在装饰器层的既有转同步，保持同步默认流前/后等待，禁止通过跳过保护或等待伪造性能收益；测试真实API函数体与返回错误。
- [x] **Step 5:** 关闭开关、同端DEFAULT、H2H/D2D仍原生；非法配置、UVM、跨步2D和不支持图形态保持拒绝。batch首错停止、保留原错误与failIdx。
- [x] **Step 6:** 跑路由及全套回归，检查CRLF未被脚本抽取/写回改变后提交。

## Task 5：收紧eager热路径并移除旧共用协议

**Files:** Engine、small_eager、log、Dispatch、`src/runtime/cmake/{runtime,v200,cmodel,tiny}.cmake`、测试CMake与文档；删除迁移后无入口的WholeCopy协议/读取器/存储/帧和旧注册，不删除仍有调用的公共设施。

**Interfaces:** eager路径日志只保存本笔必要标量；大包/graph信息仅在对应路径构造。公共Driver、AES、ProgressExecutor、HostCompletion保持现有合同。

- [x] **Step 1:** 添加eager路径隔离断言：命中后不创建图资源/大包队列、不读取其他协议、不排AB/搬运任务；小包代码无round/model/replay/tag字段依赖。
- [x] **Step 2:** 默认日志保持错误级，诊断元信息只在所需路径/日志级别构造；不要为减少标量复制新增每请求堆分配。
- [x] **Step 3:** 保留必要同流准入与请求列表同步。与007比较新增锁/线程/任务数量；没有需求依据的不增加。不要以“分离模块”为由破坏同流ticket与原生提交顺序。
- [x] **Step 4:** 删除旧WholeCopy与统一帧“所有路径共用”入口；将`secure_dma_whole_copy_dispatch.cc`改名为`secure_dma_wait_dispatch.cc`，平台能力方法改为`SupportsSecureCopy`，仅保留协议无关的ValueWait下发。SmallGraphResource直接覆写RequiresHostActivation，移除旧IsWholeCopy命名依赖。更新全部构建清单、真实operator_dispatch和日志测试，确认无残留旧协议名字/魔数/不可达回退分支。
- [x] **Step 5:** 更新iter-015报告、设计说明和AICPU README，明确三个协议、六个导出、尺寸和env兼容性、同步保留语义、所有尚未真机验证项目。
- [ ] **Step 6:** 已完成停止本机测试前的四套主机验证、一次独立整分支审查和源码收尾提交；按用户后续“本机不进行测试”的指令，最终模式收尾的回归执行留待目标环境。本项不虚记为最终HEAD通过。

## Task 6：真实构建、配套交付及eager性能验收

**Files:** `R/docs/reports/secure-dma/iter-015.md`及设备报告；性能原始输出保存在工程外部结果目录，不放Vault。acceptance仓脚本只读复用。

**Interfaces:** 输出007/014/015的安装二进制身份、实际入口路由、相同保护范围下的正确性与性能数据；没有真机结果时状态仍pending。

- [ ] **Step 1:** 在实际Linux/CANN产品环境构建Runtime与算子包，记录编译器、驱动、两个提交、产物SHA、六个导出及op-info；检查fast控制对象不含正常计时/日志。
- [ ] **Step 2:** 部署匹配的015组合，核对实际加载库而非仅看分支名；错误组合/缺少算子必须明确失败。
- [ ] **Step 3:** 先审查既有`acceptance/scripts/2x_run_device_tests.sh`对旧算子名称、协议和日志的假设，只读复用其兼容的Memcpy/模型用例。已核对的acceptance/src/secure_dma_bench.cpp仍依赖旧ASCEND_SECURE_DMA_CHUNK及DONE/SHIP分解，不能直接采信其chunk sweep和阶段结论。015专用探针置于Runtime的`tests/secure_dma_device/iter015_memcpy_probe.cc`、该目录CMakeLists.txt与README，调用公开ACL接口并支持pinned/pageable、sync/async、长度/样本/预热参数及原始延迟输出；只复用旧bench兼容的初始化/计时方法，不修改冻结acceptance。按真实device.env完成设备正确性与新算子/graph/large回归，记录实际命令和结果，不把旧工具不识别新算子直接判成产品失败。
- [ ] **Step 4:** 独立跑eager小包H2D/D2H长度矩阵，记录p50/p95/p99、有效poll数、wire字节/调用数，以及D2H Device开始、Device完成到Host交付尾部；默认fast和错误日志。
- [ ] **Step 5:** 固定当前推理工况交替跑007/014/015，记录TPOT分布及多轮统计；profiling另跑，不能把诊断开销混进正式计时。014/015按相同完整保护范围直接比较；007若包含未保护同步/EX调用，原始TPOT标为历史参考，其已保护小包用作机制/微基准基线。按运行时调用画像分开新增同步保护成本，禁止通过关闭015部分保护来“对齐”。
- [ ] **Step 6:** 对照设计的性能判据：相同已保护路径不得有相对007可辨识的回退；若仍回退，以阶段证据定位，不用“调用次数减少”宣布成功，也不擅自加第二轮架构改造。
- [ ] **Step 7:** 单列图/大包性能和同流/跨流混合争用，防止把它们的收益当eager收益。同步默认流与共有准入成本如暴露，记录为下一项具体问题。
- [x] **Step 8:** 已报告已验证/未验证范围及提交；无真机数据，不声称性能修复。分支/工作树保留，推送/合并/发布按后续用户指令进行。

## 方案自检

- 每个用户硬约束有对应设计段与任务；三种协议与六个导出名唯一且前后一致。
- eager小包D2H提前执行、wire=L+40、一次job和错误完成字都有先失败再通过的行为证据。
- fake_dispatch的READY=1及唯一读取器硬编码明确纳入修改，避免测试替产品维持014错误假设。
- 同步默认流、large逐片算子、现有worker/准入策略是明示的本版选择，不混称用户指定；不以兼容为由保留旧协议失败回退。
- Task 1/2迁移过渡只允许未迁移路径显式使用014入口，Task 3结束必须全部移除，不得交付半迁移版本。
- Tasks 0–4已完成；Task 5实现/审查完成，最后源码收尾未按用户要求在本机复测；Task 6仅完成探针/交付准备与范围报告，目标构建、真机正确性与性能均pending。详见iter-015报告。
