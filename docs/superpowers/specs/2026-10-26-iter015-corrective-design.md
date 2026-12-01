# iter015 纠偏设计：以 eager 小包性能为首要目标

状态：用户已授权实施；代码与主机证据见 [iter015报告](../../reports/secure-dma/iter-015.md)，真机性能待验收。日期：2026-10-26。

## 1. 目标与依据

从 Runtime `9b9efba50`、AICPU `7fd3986` 的 iter014 出发生成 iter015。Runtime iter007 `7c2f7f282`、AICPU `5967dee` 是小包控制流与完成语义基准。本人已报告014的TPOT比007慢；本设计不把尚无阶段计时的归因写成已确认根因。

用户要求：

1. 014原本应只增加大包分片、整理代码、覆盖同步接口；015纠正额外改变的处理逻辑。
2. eager小包是性能关键，尤其不应为图回放或大包复用承担额外协议、校验和等待。
3. 大小包不共用描述符和设备算子。
4. eager与图模式可以使用不同协议、不同算子，不以统一为设计目标。
5. 可合并原本分开的传输，但不能顺带改变原执行顺序、依赖和生命周期。

## 2. 本方案的工程选择

以下是为落实目标提出的选择，不表述为用户逐项指定过的要求：

- 首版划成三类协议及业务算子：eager小包、图小包、大包。大包内部先保留014已实现的eager/graph生命周期，不预造第四套协议。
- eager小包恢复007的EMPTY/FULL交接；使用40B CTR1头直接跟随密文，无014新增24B前缀、round、tag、帧尾补零及其检查。
- 图小包先把014的协议和回放资源逻辑隔离出来；大包先把014的单层分片、AB/四Host暂存流水隔离出来。两者各有类型和算子，不经过eager小包读取器。继承范围和额外成本明确列出，不宣称它们已恢复007性能。
- 大包首版仍每片ValueWait+算子；整笔一个算子内部循环不在本次纠偏中新增。该选择用于控制改动范围，不作为用户已指定的大包最终形态。
- 同步接口首版保留014的默认流前/后同步语义；不在同一迭代新增专用同步stream或stream池。其成本与同一路径回退分开报告。
- 现有HostCompletion、ProgressExecutor及Host密码后端保持。先不新增绑核、自旋、优先级、worker池或新的资源配额。共有提交顺序保护保留，混合负载中的锁/worker争用单独观测，不声称已实现资源隔离。

## 3. 路径及算子边界

| 路径 | Host模块 | Device描述符 | 默认算子 | 诊断算子 |
|---|---|---|---|---|
| eager小包，sync/async | EagerSmallQueue/Request | EagerSmallDescriptor | SecureDmaSmallEager | SecureDmaSmallEagerProfile |
| 图小包 | SmallGraphQueue/Resource | SmallGraphDescriptor | SecureDmaSmallGraph | SecureDmaSmallGraphProfile |
| 大包，eager/graph | LargeCopyQueue/Request | LargeCopyDescriptor | SecureDmaLarge | SecureDmaLargeProfile |

大小包类型必须是不同的struct，不使用typedef/别名伪装分离；三个Device读取器在解析任何业务字段前先检查各自magic。不得用一个设备入口读取描述符后再判定大小包/eager/graph。

允许共用AES-CTR、密钥结构、NonceSource、40B CTR1编码、内部Driver搬运封装、系统内存屏障、HostCompletion，以及不读取协议字段的官方AICPU参数解析/错误映射包装。协议状态转换、描述符解释、回放控制不放进这些公共函数。

fast/profile是每类算子的编译期诊断版本；全局ASCEND_SECURE_DMA_OPERATOR=fast|profile仍在Context创建时冻结。相同库部署全部六个导出和op-info；无旧SecureDma名字或旧协议回退。

## 4. eager小包协议

### 4.1 描述符与载荷

EagerSmallDescriptor保持128B、64B对齐，状态字独占第二条cache line；这是沿用007的控制块对齐，不是载荷帧补齐。

| 字段 | 偏移/长度 | 用途 |
|---|---|---|
| magic | 0/4 | 0x45533135，ES15布局标识 |
| direction | 4/4 | H2D=0，D2H=1，沿用Direction |
| deviceAddr | 8/8 | H2D目的或D2H源业务Device地址 |
| deviceSlotAddr | 16/8 | 本请求独占CTR1载荷槽 |
| totalLength | 24/4 | 本笔明文长度 |
| abortStatus | 28/4 | Host失败解除H2D等待使用，正常为0 |
| d2hNonce | 32/12 | 仅D2H初始化；本描述符仅执行一次 |
| reserved | 44/20 | 固定初始化为0 |
| stateAndResult | 64/8 | 低32位EMPTY=0/FULL=1，高32位有符号结果 |
| padding | 72/56 | 状态字cache line的布局留白 |

载荷恰为`40B CTR1头+L字节密文`，线长L+40，不加24B前缀，不按64B凑整、不扫描补零。H2D nonce只在CTR1头传一次；不再另外上传描述符nonce镜像。基本长度、范围、布局和key检查保留。

Host发布EMPTY/FULL时高32位为0。Device完成时将本方向终态和结果合成一次8B发布；Host按低32位判断阶段，并解码高32位，不能因失败结果不为0就永远等不到“精确终态”。结果编解码覆盖正、负非零值。

### 4.2 H2D

1. 按请求分配独占Host/Device暂存，初始化并上传描述符。
2. 建立007式HostTicket，排一个完整Host job；流中提交ValueWait(FULL)+本路径专用算子。
3. Host等待前序Host访问就绪，读取业务输入、生成新nonce、AES-CTR加密。
4. 同步上传完整CTR1载荷；再独立发布FULL，之后MarkHostAccessReady。
5. Device解密至业务目的，最后一次请求访问发布`Pack(EMPTY,result)`。
6. Host读一次完成字取得阶段和结果；尚未完成则沿用原执行器重试。成功后释放暂存、完成ticket。

### 4.3 D2H

1. 按请求分配并初始化描述符，state=EMPTY，d2hNonce为本请求新随机值。
2. 排一个Host job；流中提交ValueWait(EMPTY)+专用算子，**不等待Host发布READY**。
3. Device流到节点即可读取业务Device源并加密，最后发布`Pack(FULL,result)`。
4. Host沿用007顺序，先等待前序Host访问就绪，再读完成字。
5. 成功后下载完整CTR1载荷、校验并解密，写Host业务目的。
6. 沿用007末尾归还EMPTY，再释放暂存、完成ticket。本轮不因eager一次性而另外删除该动作。

Nonce唯一性保留；不需要回放round并不意味着可以复用密码nonce。eager请求不能被重新Activate，不继承CaptureResource，也不持有图轮次、AB槽、frameTag或model/replay字段。

### 4.4 正常搬运下限

P为完成轮询次数，P≥1。H2D：1次载荷上传+1次FULL发布+P次完成读取；D2H：P次完成读取+1次载荷下载+1次EMPTY归还。各加1次eager描述符初始化，双向最低均4次Driver同步搬运。此为调用计数，不是硬件耗时保证。

## 5. 图小包与大包的隔离

SmallGraphDescriptor从014字段迁出为独立128B类型，magic=0x47533135；保留该路径的BLOCKED/READY/COMPLETE、tag/round、64B帧及跨replay nonce处理。SmallGraphQueue只接受CaptureModel资源，捕获时分配，回放前Activate，安全销毁时释放。

LargeCopyDescriptor为独立128B类型，magic=0x4c473135；保留014分片控制字段、两Device槽、四Host暂存、并行密码与独立搬运逻辑。其设备读取器每次只处理一个分片，eager/graph生命周期仍由LargeCopyRequest管理。

图小包与大包的帧头可采用014字段布局，但分别定义/解释各自协议，不含EagerSmallDescriptor。密码函数可共用，协议读取器不可通过一个WholeCopy入口共享。两类算子均拒绝另外两类描述符。

图小包保留原形状/Host producer限制；图大包保留整图禁止重叠准入和Device停止证明。保留现有HostCompletion及取消合同，不因拆分而削弱。

## 6. 路由与尺寸

先按实际模式和完整长度选路径，再做该路径的分配、日志字段准备和设备提交。

- eager小包上限`B_e=min(T,M−40)`，wire=L+40。
- 图小包上限`B_g=min(T,M−64)`，wire=align_up(L+64,64)。
- 超过本模式小包上限的完整请求进入大包；大包片长仍按`min(T,M−64)`向下64B对齐，小于64时保留正值。
- T按同步/异步配置分别读取，默认16MiB；M取本API和方向实际原生上限。
- 路由预检、Engine::CheckSize和真正提交必须使用同一模式/几何规则；边界不能先走一种算法、提交再走另一种。
- 保留H2D/D2H、EX、DEFAULT、连续2D、batch、HostTask、RT/ACL/RTS覆盖；pageable前置转同步逻辑不改。H2H/D2D原生、UVM/跨步2D等原拒绝边界保持。

同步小包也使用EagerSmallQueue，sync/async差异只在既有外层等待。eager小包命中后不创建图资源、不初始化大包队列，不调用图/大包解析器；默认错误日志级别不构造整套图/大包诊断元信息。

## 7. 顺序与失败合同

- 保留同stream HostTicket与原生任务提交顺序的一致性。不得为了隔离队列直接删除共有准入保护。
- 原WholeCopyQueue持有的那把共同提交锁移至Engine所有，作为协议无关的submissionMutex。eager小包/图小包Queue借用同一锁并在Copy内取得；大包由Engine取得后调用其Queue。eager小包不再额外叠一层提交锁；请求列表同步仍使用这把锁。Large保留独立短注册锁供Shutdown取消被阻塞的提交，Shutdown仍先取消Large再关闭小包。Engine成员销毁顺序保证Queue先于所借锁销毁。
- H2D仍先完成载荷上传再发布FULL；不得把多字段DMA视为原子发布。
- D2H仍以Host明文交付定义最终完成；Stream/Event不能在Device仅产出密文时报告成功。
- H2D提交部分失败且尚未发布FULL：尽力写abortStatus再发布FULL，Device只消费错误，不写业务明文。
- D2H没有新READY门槛；取消按007停止Host访问并隔离未证明退休的Device内存，不能为方便取消再加Host前置握手。
- 拆分保持图取消/销毁的真实Device停止证明；超时不授权释放仍可能被访问的分配。
- 不改变AES算法、密钥来源，不增加明文或旧协议降级路径。

## 8. 验证与完成定义

### 行为回归必须先在014上失败

- 暂停Host worker首个Driver访问，Device侧eager小包D2H仍应能生产密文；014的BLOCKED/READY会使该测试失败。
- 1/15/16/17/63/64/65等长度的payload wire应为L+40，不得出现24B前缀、凑整、额外nonce上传或独立result读。
- 正常eager双向仅各一次Host/Device分配、一个Host job、一个ValueWait和一个专用算子，且完整保留HostTicket及D2H末尾EMPTY。
- 对三个算子交叉喂三个描述符：不匹配时在解析业务字段、取key或写输出前拒绝。

### 保留的必要验证

- Runtime配对真实AICPU读取器，双向roundtrip、受保护尾页、故障注入、部分提交、取消/退休证明、跨流Event、同流大小包混合顺序。
- 图小包多轮变输入/nonce；大包跨AB尾片、Host四缓冲背压；图大包重叠拒绝、取消、销毁。
- 全部公开入口和模式尺寸边界、batch首错/failIdx、配置错误缓存和关闭策略。
- 六个AICPU导出、op-info、builtin/side-load名称与16B属性ABI一致；fast对象无正常日志/计时符号。
- Debug/UBSan完整主机套件，真实Linux/CANN构建与部署另列证据；Host桩测试不证明性能或DMA可见性。

### 性能判据

第一主指标是相同推理工况的eager小包相关TPOT，配套H2D/D2H小包微基准和Host/Device阶段计时。对照007/014/015，固定驱动/设备/密码后端、日志配置、模型参数、QoS、CPU环境、保护调用范围；采用交替配对多轮及分布统计。

015须消除相对007同保护路径的可辨识回退；微基准至少解释搬运计数、D2H启动等待和Host交付尾部。实际推理TPOT首先比较保护范围一致的014/015；007在相同业务中若有未保护同步/EX调用，原始TPOT只能作历史参考，同时使用其已保护小包路径作机制对照。新增同步保护的成本单列，不冒充同一路径回退，也不通过跳过同步保护得到“恢复性能”的结果。未规定任意新的百分比容忍阈值，小于测量分辨率时不声称改善。

图和大包做正确性与现有功能回归，性能单独报告，不以它们的优化收益替代eager小包TPOT验收。

## 9. 实施范围与阶段

仅Runtime/AICPU。执行时从上述两个014提交创建配套`codex/iter015-corrective`工作分支，不直接改014；acceptance不改。所有构建、数据与中间件在工程或/tmp，绝不写Vault。

实施顺序：先锁住014上的行为失败用例；建立独立eager小包闭环；拆出图/大包描述符和算子并完成模式路由；回归全部入口及生命周期；最后真机对比。未经过本设计审阅，不开始产品代码修改。

依据：现行`docs/reports/secure-dma/iter-014.md`、`docs/design/features/secure-dma-iter007.md`，及本次对`secure_dma_whole_copy.cc`、`secure_dma_large_copy.cc`、`secure_dma_route.cc`、设备读取器和真实宿主测试的逐路径审视。
