# iter-014：统一帧、大小包流水、Device workers 与双算子

- 更新：2026-09-24；两仓开发分支 `codex/iter014-prune-paths`，交付远端分支 `iter-014`。
- 源头基线：Runtime iter-007 `7c2f7f28232b68bdea8500a23e4495cad3f20100`，AICPU iter-007 `5967dee82b18a6a9b99610f07733f34435b00aa4`。
- 本次增量起点：Runtime `b5221c462`、AICPU `c3e073e`。
- 验证边界：本地 macOS arm64 CPU 测试；未完整 CANN 产品构建、部署或真机验证。

## 当前结构

```text
同步 / 异步 / 图捕获 / 连续 2D / 批量 H2D、D2H
  → 统一安全入口，冻结配置、校验方向与平台
  → 按完整原始请求判断大小
      小包 → 一个完整任务、一帧、各一个 Host / Device 暂存
      大包 → 单层分片、两个 Device 槽、四块 Host 暂存
               N 个共享计算 worker + 1 个共享搬运 worker
  → 相同的帧布局、描述符、READY / 完成协议与设备算子
```

小包继续使用精简单任务，不进入 A/B 调度器。用户确认大小包共用内存和交互优化，因此本次同步修改两者的帧格式、存储分配和控制通信；此前“小包源码/协议逐字节冻结”仅是早期大包阶段约束，不再描述最终版本。密码算法仍为 AES-256-CTR，CTR 不提供认证。eager 请求完成后释放；图资源按每图、每个原始拷贝节点保留至安全销毁。不存在 Stream 常驻载荷池。

新帧和描述符与旧构建不兼容，Runtime 与 AICPU 必须成对交付。旧 magic、非法配置、所选算子缺失、分配/提交/密码/Driver 错误均明确失败，没有旧协议、另一算子或明文回退。

## 配置和边界

```bash
export ASCEND_SECURE_MEMCPY=1
export ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES=16777216
export ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES=16777216
export ASCEND_SECURE_DMA_OPERATOR=fast
export ASCEND_SECURE_DMA_WORKERS=2
# ASCEND_SECURE_MEMCPY_KEY 沿用既有密钥配置方式。
```

同步和异步阈值 T 独立，默认均为 16 MiB，接受严格的十进制整数字节数 `1..268435456`。两个阈值和算子选择在 Context 创建安全 Engine 时读取并冻结。旧 `ASCEND_SECURE_MEMCPY_MAX_BYTES` 只要存在就报错；空值、零、负数、后缀、空白及越界均拒绝，不采用默认值继续。总开关只接受精确的 `1`、`0` 或未设置；配置错误及初始化失败按 Context 缓存，关闭后的 Engine 也不能变成明文旁路。

M 是当前 API/方向/平台的原生单次上限：同步 256 MiB，异步采用实际原生尺寸函数（UB 256 MiB，非 UB 64 MiB）。整个 DMA 帧，包括帧头和补齐，都必须不超过 M：

- 有效小包明文上限 `B = min(T, M − 64)`；原始请求 `L ≤ B` 走小包，否则整笔进入大包。
- 大包明文片长 `C = floor(B / 64) × 64`；B 小于 64 时保留其正值。
- 每片实际 DMA 长度 `F(n) = align_up(n + 64, 64)`，尾片只读取实际业务长度。
- 只有这一层逻辑分片；安全路径在原生循环前接管完整请求。取消原先 `min(L,M) ≤ T` 的兼容例外。安全关闭时原生逻辑保持。

| 配置 / 请求 | 明文分片 | 帧长 |
| --- | --- | --- |
| 默认阈值，16 MiB 请求 | 小包一帧 16 MiB | 16 MiB + 64 B |
| 默认阈值，1 GiB 请求 | 大包 64 片，每片 16 MiB | 每帧 16 MiB + 64 B |
| T=M=256 MiB，256 MiB 请求 | 256 MiB − 64 B，加 64 B 尾片 | 256 MiB，加 128 B |
| T=65 B，130 B 请求 | 64 B、64 B、2 B | 每帧 128 B |

Driver 仍可在内部按映射段拆成 DMA 工作请求；这不构成 Runtime 第二层分片，也不保证一次 Driver 调用就是一个物理 DMA 工作请求。

## 共同内存布局与交互

每笔请求/捕获节点只做一次 Device 分配和一次 Host 分配。Device 块包含 N 个 128 B 描述符，再放 1 个或 2 个帧槽；Host 块包含 1 个或 4 个帧槽。两侧各预留 63 B 对齐空间，只向 Driver 释放原始分配基址。

| 资源 | 小包 | 大包 |
| --- | --- | --- |
| Device 总分配 | `128 + F(L) + 63` | `128N + 2F(C) + 63` |
| Host 总分配 | `F(L) + 63` | `4F(C) + 63` |
| Host 调度 | 一个完整任务 | `min(N,计算worker数,4)` 个密码任务 + 1 个搬运任务 |
| Device 任务 | 一个 ValueWait + 一个算子 | 每片一个 ValueWait + 一个算子 |

大包载荷暂存不随总长度增长，但描述符和设备任务数量仍随片数增长；并发请求/图节点的资源会叠加，没有全局内存配额。默认 1 GiB 请求约为 Device 32 MiB、Host 64 MiB 载荷暂存，另有 8 KiB 描述符及少量帧头/对齐开销。

每帧依次是 24 B 前缀（控制块标识、轮次、magic、版本、方向）、原有 40 B CTR1 头（含 nonce）、密文、零填充；密文从偏移 64 开始，帧基址和长度均按 64 B 对齐。校验实际长度、标识、轮次、方向和补齐，不越界读取业务数据。描述符只携带 Device 业务地址，不携带 Host 业务地址；第二条 64 B 缓存行只放控制字。完整 ABI 见[统一帧设计](../../design/features/secure-dma-iter014-unified-frame.md)。

- H2D：Host 加密 → 一次上传完整帧 → 单独发布 READY → Device 解密 → 读取完成字。
- D2H：Host 发布 READY → Device 加密并完成 → 读取完成字 → 一次下载完整帧 → Host 解密交付。
- READY 仍独立发布，保证载荷先到达；不把多字段 DMA 当原子事务。Device 把完成标记和有符号返回码合入一次 8 B 发布；这仍是最后一次请求内存访问。
- 正常执行不单独传 nonce，也不单独读取 status。Host 错误收尾仍写 abort status 再发布 READY。
- 描述符初始化借首块已分配 Host 帧分批拼装和上传，不增加与 N 成比例的 Host 临时数组。设每批可容纳 `q=floor(F/128)` 个描述符，初始化次数 `K=ceil(N/q)`；最小帧 128 B，q 至少为 1。
- 小包 D2H 可先允许 Device 生产密文；Host 下载/解密交付仍等待前序 Host 依赖。大包没有空闲 Host 缓冲时不轮询完成字。

## 底层 memcpy 次数

仅统计安全通道的 `Driver::MemCopySync`，不含框架参数/SQ 提交、Driver 内部拆分及失败收尾。P 为本帧完成轮询次数，P 至少为 1；下表是正常路径，最低值不是硬件实测。

| 每帧动作 | H2D 业务 | D2H 业务 |
| --- | --- | --- |
| 完整帧 | H→D 1 次 | D→H 1 次 |
| READY，8 B | H→D 1 次 | H→D 1 次 |
| 完成标记 + 返回码，8 B | D→H P 次 | D→H P 次 |
| 正常合计 | `2+P`，最低 3 次 | `2+P`，最低 3 次 |

eager 小包加一次初始化，最低 **4 次**；图小包每轮最低 **3 次**。N 片大包 eager 最低 **3N+K** 次，每轮图回放最低 **3N** 次，捕获阶段另有 K 次初始化。图回放不重传整个描述符。相比旧实现，合并的是 nonce/帧及状态/结果，描述符也批量初始化；每帧业务载荷仍只搬一次。

## API 与图

| 入口 | 安全开启时 |
| --- | --- |
| `MemCopySync` / `MemCopySyncEx` | 整笔接入 Engine，开始前和末尾同步；不逐片同步 |
| `MemcpyAsync`，含 David | UVM/地址改写前冻结路由，在原生循环前按完整请求接管；传入该 API 的实际原生上限 |
| DEFAULT / H2D、D2H EX | DEFAULT 按 Driver 属性判向；EX 映射到对应加密方向 |
| 连续 2D 同步/异步，含 David | 校验乘法溢出后共用 1D 安全入口；带跨步 2D 明确拒绝 |
| `MemcpyHostTask` | 支持平台走同步安全入口 |
| `MemcpyBatch` | 全批预检后逐项同步安全拷贝 |
| `MemcpyBatchAsync` | pageable 成员使用同步模式，其余使用实际异步模式/上限 |
| ACL / RT / RTS 包装 | 经现有参数校验与方向转换到上述入口 |
| descriptor / pointer-mode APIs | 公开参数仅允许 D2D；内部描述符元数据写入不是业务载荷旁路 |

H2H/D2D 和安全关闭时保持原路由。DEFAULT 在确认同端时也可继续原路由；跨端或方向无法确认遇到初始化错误则拒绝。MANAGED/UVM、不支持平台/SQ/捕获形态、同步捕获及缺少图归属均报错。批量任意成员失败立即停止并填写 failIdx，不能用后续成功覆盖前错；已提交成员不提供事务回滚。

图捕获只分配每节点资源、记录 ValueWait/算子，不开始 Host 工作。回放由 CaptureModel 在设备启动前 Activate，读取本轮源数据；资源跨回放保留，轮次和 D2H nonce 持续推进。成功终态与精确 READY 不相等，下一轮不会凭上一轮终态误启动；不重置旧 nonce。设备消费轮次，D2H 在可能失败的 key/crypto 前消费 nonce；失败节点不再回放，溢出拒绝。

大包图沿用 software SQ、单捕获流、无条件分支和无未证明 Host 生产者的限制，并增加整图启动准入：图尾仍执行或 Host 尚未交付时拒绝重叠回放，不污染活跃轮次。小包不加入大包 A/B 状态机或大包专属整图准入规则。取消等待 Host 访问退出；图持有缓冲直到得到设备停止证明。无法证明 Device 退休时隔离分配，不能以超时替代安全释放证明。

## Host 线程、顺序和失败

同一进程内 Runtime Device 的 Context 共享 N 个计算 worker 和固定 1 个大包搬运 worker。`ASCEND_SECURE_DMA_WORKERS` 控制 N，默认 2，即总计 3；首次创建该 Device 服务时冻结。非法计数或线程启动失败直接报错。两个池沿用条件变量/定时重试，没有自旋、绑核或每请求线程。

小包由计算池执行完整任务。大包最多四块 Host 暂存并行计算，计算期间不持请求锁；已领取和已完成分开计数。搬运独立于计算池，H2D 按片序上传，Device 解密完成才还槽；D2H 下载后即可还 Device 槽，Host 解密独立推进，最终完成包含全部明文交付。Host 密码、DMA 与 Device 密码共用同一层片计划，不再次细分。

同流大小请求共用原提交锁，使 HostTicket 和原生任务顺序一致。eager worker 在有限原生队列可能阻塞提交前启动；提交中的生命周期单独保护。Host 访问服从前序依赖。大包看门狗衡量停滞时间，实质片进展刷新预算，等待前序 Host 依赖不消耗本请求停滞预算；小包保留原有超时策略。同步 Driver 调用本身不能被这个 worker 看门狗抢占。

部分提交/传输失败尽力写错误并解除已接受的 ValueWait；不能证明设备停止时保留 Device 分配。如果 Driver 连错误都无法写入，需要外部流/设备恢复。没有安全降级或明文重试。

## 两套算子与路径日志

同一 `libaicpu_kernels.so` 提供两个入口，共用参数解析/帧实现，按固定包装分别编译；密码实现只编译一次。

| `ASCEND_SECURE_DMA_OPERATOR` | 符号 / 注册 / NodeDef | 行为 |
| --- | --- | --- |
| 未设置或 `fast` | `SecureDma` | 仅错误日志；正常日志参数、打点对象和时钟调用编译时移除 |
| `profile` | `SecureDmaProfile` | 错误 + INFO；parse、key、crypto、publish、total 阶段耗时 |

选版在 Context 初始化时冻结；空值/未知值报错，builtin 和显式库加载使用相同选定名称。仅支持 `scc_dma_args` 精确 16 B 属性；旧 ioAddr 参数旁路删除。终态后的日志只用预先保存的标量，不能再访问请求内存。profile 的 total 不包括 Host、DMA 或设备调度，也不包括参数解析；平台须允许 INFO。不记录密钥、nonce 或载荷。

Runtime 默认 `ASCEND_SECURE_DMA_LOG=error`，成功安静；`info` 提供路径和流诊断，独立于算子选版：

| 字段/记录 | 含义 |
| --- | --- |
| OPERATOR / WORKERS | 算子符号/加载方式；计算、搬运、总线程数 |
| path / decision / reason / status | small-whole、large-pipeline，选择/激活/完成/拒绝及原因 |
| call / mode / direction / bytes | sync/async，eager/capture/replay，方向和完整请求长度 |
| requested_threshold / limit / native_limit | 配置 T、有效上限 B、实际原生 M |
| plain_slice / wire_frame | 当前请求的小包长度或大包片长，以及对齐后帧长 |
| pid / device / context / xfer | 进程、设备、Context 快照和请求号 |
| stream / default_stream / stream_flags | API 调用流与默认流身份 |
| task_stream_snapshot | Engine 入口任务流快照；不冒充最终实际流 |
| TASK.task_stream / task_id_snapshot / task_sn | 实际任务提交位置保存的流、任务槽快照和序号 |
| model / round / replay_stream / ctrl | 图、轮次、实际回放启动流和控制地址 |
| SLICE.slice / slices / slice_bytes / capacity / slot | 片号、数量、实际长度、容量及 A/B 槽 |
| transport | driver-sync，worker 内同步密文搬运 |

ROUTE/SETUP/RUN/DONE 分别表示选择、资源就绪、Host 激活、Host 完成；TASK accepted 只代表提交接受。worker 和提交并行，日志可能交错。执行日志 round 与帧内轮次一致：eager 为 1，图按回放递增，尚未激活为 0；片号使用 SLICE.slice。设备 profile 的 request 对应 Host ctrl。流水已选择后的失败保持 large-pipeline / driver-sync，前置拒绝使用 large / none。图轮次完成仍保留缓冲，DONE 不表示已释放。工作线程只使用保存的流/Context 标量，避免完成时解引用已退休对象。

## 清理范围

移除 Native 小 H2D/SmallCopy 专线、旧 ChunkedCopy 和 replay channel、无入口 RunHostSide、专有 callback/trace/状态机/控制旋钮及对应构建和测试。旧 no-crypto 后端删除，相关宏或开启的 CMake 开关直接拒绝构建。AICPU 删除单路中转层、ioAddrs 参数分支、Host nonce/fingerprint 和未编译 OpenSSL 分支；Runtime 删除孤立 barrier 和未编译 Device AES 分支。

本次统一帧还移除旧描述符 Host 地址、旧 FULL/EMPTY 协议、正常 nonce/status 单独拷贝、逐描述符分配/上传及小包原生循环兼容例外。仍有实际入口的显式算子加载、通用 callback/notify、Stream/Event HostCompletion、Host nonce 和 AES 保留。

## 验证

提交前重新构建的完整结果如下；四份构建日志无 warning/error，UBSan 无报告。新增回归先在旧实现上复现多次分配、旧线长边界和旧设备协议失败，再验证修复。

| 套件 | Debug | UBSan |
| --- | --- | --- |
| Runtime 主机套件 | 21/21，9.82 s | 21/21，12.26 s |
| AICPU 双入口主机套件 | 5/5，3.05 s | 5/5，4.76 s |

三路独立审查覆盖 Host 存储/并发/生命周期、API 路由/图/几何、设备协议/双算子。未发现待修复的功能问题；两处日志问题（eager round 混用片号、已选流水失败显示 none）已补充先失败的断言并修复，复审关闭，随后重跑 Runtime 两套完整回归。

三个协议/帧头跨仓逐字节一致；两仓头独立通过 C++14 严格语法检查。实际测试产物各有一个 SecureDma / SecureDmaProfile 导出，两个 fast 控制对象无 clock_gettime / ProfileStage 符号。两仓 diff 空白检查通过，原生 API 文件保留既有 CRLF。

- Runtime 配对真实 AICPU 读取器：小包/大包、双向、尾片、图多轮、nonce/轮次、资源取消/停止证明、有限提交队列、Device workers 和 Host 依赖。
- `unified_frame`：受保护业务尾页，1/17/63/64/65 等对齐边界，错误标识/轮次/补齐、每侧一次分配、初始化分批、每次 Driver 调用分类、eager 和三轮图回放；无 Host 空槽时不轮询，小包 D2H 可先允许生产。
- 路由测试抽取真实生产函数体，覆盖原始请求接管、64/256 MiB 上限含头、非对齐/小于 64 B 阈值、DEFAULT/EX/2D/批量/pageable 和安全关闭的原生行为。巨大尺寸使用虚拟地址/记录调度，不执行巨大密码载荷。
- AICPU 同时执行两个实际导出，覆盖 OpenSSL 差分、旧布局拒绝、缺密钥、终态后撤页、快速版零正常日志/计时、诊断阶段；单独注入部分写入后 AES 失败，确认已消费的 nonce/轮次不会复用。
- 原有 Context policy、批量首错、通用 callback/notify、HostCompletion、实际算子 Dispatch、日志对象退休与线程隔离回归保留。

CPU fixture 替换 Driver/Stream/平台外围，不验证真实 SQ 调度、DMA 可见性、设备 watchdog 或端到端性能。本地直接编译完整 CANN Driver 包含链仍受 macOS 缺 Linux 系统头限制，不声称全产品构建通过。

```bash
export PATH=/tmp/ascend-iter014-tools/bin:$PATH
cmake -S tests/secure_dma_host -B /tmp/iter014-graph-debug \
  -DCMAKE_BUILD_TYPE=Debug -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3 \
  -DAICPU_SOURCE_DIR=/Users/zhuhuifeng/Projects/AscendCCv2/.worktrees/iter014-aicpu
cmake --build /tmp/iter014-graph-debug -j4
ctest --test-dir /tmp/iter014-graph-debug --output-on-failure
```

Runtime C++14，UBSan 独立目录 `/tmp/iter014-graph-ubsan` 加 `-DSECURE_DMA_UBSAN=ON`；AICPU C++17，双入口目录 `/tmp/iter014-dual-aicpu-{debug,ubsan}`，UBSan 使用 `-fsanitize=undefined -fno-sanitize-recover=all`。两仓警告视为错误，AICPU 完整命令见其 README。
