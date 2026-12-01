# iter-006：四路 AES 基线上的小包控制优化

状态：**已收到真机报告：干净包 #23 正确性通过，小包微基准改善；E2E 快慢两态，收益未稳定定标**。日期：2026-09-08。业务目标：小拷贝，尤其 D2H，降低提交、控制往返及尾延迟。

## 基线和版本构成

本轮最终组合为 **iter-004 设备四路 AES + iter-006 分片修复、资源复用、双状态字 SmallCopy**，不含 iter-005 ParallelFor。

2026-09-08 用户明确：iter-005 因没有明确收益而未合入，留作备选；当前主线继续推进本轮小包优化。

| 层 | 版本/归属 | 说明 |
| --- | --- | --- |
| 上游业务 | M-RoPE 修复 `531b925` | 后续真机对照固定该修复；本次未修改业务仓 |
| Runtime 资源复用 | `8a198e030` | 修短拷贝分片、池和协作执行器 |
| Runtime SmallCopy 代码 | `20b5fd3c175657f3f0a3fa40b992c199cdd3fdec` | 当前 Host 代码基线；本次新增迭代报告 |
| AICPU SmallCopy 原基线 | `a7381ac86235ab2da2370dcde75a991e7f23a462` | 在串行 CTR 上新增小包算子协议 |
| AICPU 四路 AES 来源 | 真机报告 `fe68075`，包 #20 | 按用户 diff 移植到上述 SmallCopy 基线；本地合入 `e7b13850a37e2fe3a1608be126ccc83a386ff317` |

iter-004 只提供 AES 数据面优化；SmallCopy 保持自己的描述符、nonce 和完成语义。二者组合不改变密文槽编码。Runtime Host 使用 OpenSSL，AICPU 在 AArch64 使用四路硬件 AES；无需让 Host 复制设备汇编。

## 改动一：修复短拷贝误分片

默认 chunk=1 MiB 时，旧 PlanTransfer 把 4 KiB 以上、1 MiB 以下的请求错误缩成 4 KiB chunk。真实两版函数的本地编译探针结果：

| 实际长度 | iter-002 chunkSize / count | iter-006 chunkSize / count |
| --- | --- | --- |
| 64 KiB | 4096 / 16 | 65536 / 1 |
| 208920 B | 4096 / 52 | 208920 / 1 |
| 256 KiB | 4096 / 64 | 262144 / 1 |

显式配置小 chunk 仍生效。历史报告 c=0 标签须结合这一缺陷解释，先修正实际片数再比较分片策略。

**2026-09-08 iter-005 回传补充：** 用户的真机 SETUP 确认旧 Runtime 的 64 KiB/256 KiB 为 16/64 片，2 MiB c=0 为 2×1 MiB。该轮 E2E 拷贝以 ≤16 KiB 为主，16 KiB 全程约 10 条；默认规划修复后 16 KiB 从 4 片降为 1 片，按 chunk 的 ParallelFor 对这类请求没有分核对象。包 #21 虽正确性通过，性能收益未辨识且实际并行状态待取证，因此继续保持本页既定的 iter-004 + 小包控制组合。完整记录见 [iter-005](iter-005.md)。

## 改动二：资源复用和调度

- 每 Runtime Device 实例共享 2 个 Host worker 与 4 MiB 空闲缓存预算。
- 每 Context Engine 独立密钥快照、请求集合和缓冲池；关闭一个 Context 不停止其它 Context。
- 单片且 ≤64 KiB 用 4/16/64 KiB 档位；每笔请求独占 lease，活跃请求互不覆盖。
- callback 激活后才读 H2D 源数据；worker 逐阶段推进，等待设备时让出，不阻塞整个固定线程池。
- Host 退休且设备已停止才复用。未证明停止的设备分配保留到 driver reset。
- Graph 节点稳定 channel、每轮 fresh nonce，准备/发布/清理串行；预留拒绝描述符处理回调分配失败。不同节点独立，同一 graph 的并发 replay 仍不受支持。

## 改动三：SmallCopy 双状态字

默认单 chunk 且 1..65536 B 启用，`ASCEND_SECURE_DMA_SMALL_COPY_MAX` 首次路由时读取一次，0 关闭。capture 冻结路由。

- 64 B `SDM1` 描述符，Host 独写 hostCommand，设备独写 deviceEvent。
- H2D：加密、发送密文、INPUT_READY → 设备解密、密钥清理、STOPPED。
- D2H：设备加密、CIPHER_READY → Host 取密文、解密到业务目的、ACK → 设备密钥清理、STOPPED。
- 每笔/每轮完整 12 B 随机 nonce，生产方使用一次；消费方比较槽 nonce 与描述符 nonce。
- STOPPED 合并状态码，且是设备最后一次请求内存访问；Host 发 ACK 本身不构成停止证明。
- READY 单独发布/观察，不假设一次 DMA 读状态+payload 是原子快照。
- Graph 保留 64 B channel，用 `SGM1` 魔数，nonce 在描述符中，replay 仅发布 ctrlAddr。

| 模式 | H2D 最少跨界拷贝 | D2H 最少跨界拷贝 |
| --- | --- | --- |
| eager | 4 | 5 |
| graph 每轮 | 6 | 7 |

包含描述符初始化及一次 payload；首次轮询即 ready、trace 关闭、无错误，graph 额外计地址发布和 Host 清理。实际轮询次数会增加，不能据此直接推断延迟减半。算法优化对 ≥64 B 完整组生效，短于一组的拷贝沿用尾段 AES；小包控制优化独立生效。

## 本地验证基线与组合复测

SmallCopy 最初提交已通过 Runtime C++14 `-Wall -Wextra -Werror` 14/14 CTest、UBSan 14/14，AICPU C++17 3/3 及 UBSan 3/3，CTR 跨后端 103 项。包括 17 个 SmallHostProgress 场景、128 笔真实 Host/设备状态机配对、不同卡/Context 的 Engine 替身测试、Graph/失败/停止证明；三个并发相关测试各重复 20 轮。

四路 AES 移植的组合复测单独记录，不能复用上述结果冒充移植后的验证。完整 Linux/CANN 构建、真实跨设备缓存一致性、设备 key binding 隔离与 p50/p95/p99 性能待真机。当前 macOS ASan 曾在初始化阶段卡住，不计为通过。

```bash
# 在 Runtime 仓根目录；相邻 AICPU 提供状态机配对，共用 Host OpenSSL。
# 四路 AES 字节互证由 AICPU 套件独立执行。
cmake -S tests/secure_dma_host -B /tmp/secure-dma-iter006-host
cmake --build /tmp/secure-dma-iter006-host -j4
ctest --test-dir /tmp/secure-dma-iter006-host --output-on-failure
# UBSan 可加 -DSECURE_DMA_UBSAN=ON

# 在 AICPU 仓根目录
cmake -S . -B /tmp/secure-dma-iter006-device -DCMAKE_CXX_FLAGS=-Werror
cmake --build /tmp/secure-dma-iter006-device -j4
ctest --test-dir /tmp/secure-dma-iter006-device --output-on-failure
```

## 真机结果

已收到 2026-09-08 真机回传，见下方“真机回传与判读”。原始报告单独保留，未把内部旧结论自动视作最终结论。进一步拆分分片/资源复用与协议增量，仍可沿用 [总览的对照方案](README.md#下一次真机对照)。

保留现有真机 acceptance，环境和实际加载库指纹与每次测量一起留存。旧 AICPU 不认识新魔数，启用 SmallCopy 需要配套更新；阈值 0 可回到旧控制协议。

详细结构见 [设计说明](../../design/features/secure-dma-iter006.md)。

## 2026-09-08 四路 AES 组合复测

AICPU `e7b13850a37e2fe3a1608be126ccc83a386ff317` 的四路核已经与 SmallCopy 合在当前开发线上；Runtime 代码保持 `20b5fd3c1` 的内容，本次 Runtime 提交增加报告和索引。

- AICPU：`-O0/-O2/-O3/UBSan` 各 4/4 CTest；其中独立 OpenSSL 差分 6003 项，真实 device 后端参与比较。
- Runtime：重新运行普通及 UBSan，均 14/14 通过；旧协议、SmallCopy、阈值路由、Graph/失败/Context/卡隔离测试保留。
- 103 项原有 CTR 跨后端检查通过；x86 AES-NI 和非设备 OpenSSL 分支编译通过。
- 独立审查检查了 asm 输入栈槽/寄存器声明、完整 nonce、计数器上限、尾段和原地行为，无新发现。

详细本地编译和微基准结果见 [iter-004 合入验证](iter-004.md#2026-09-08-本地移植验证)。这些是本地组合回归；后续收到的真机证据单独记录如下。


## 2026-09-08 真机回传与判读

来源：[用户回传原文](iter-006-device-report-20260908.md)。以下为报告级证据；未访问真机、原始日志或自行重跑。原文含多次订正与未同步更新的段落，保留原样以便追踪。

### 包构成与可信结果

- #22：SHA `7a4bdc268739e68c`，含 iter-005；对照 #21 也含 iter-005。
- #23：SHA `216f3a54`，报告称干净组合（无 iter-005），真机 2x 44/0 + 三证据 PASS。干净线报告引用 `e7b1385` + `c6601e1` → `7b47714`，镜像 `5e6e67fa`；未在本地核验新增对象。
- Runtime 报告安装树 `runtime-9.1.0-iter006`，libruntime 指纹 `8fcf2061`。
- #22 小包 H2D 1 B/512 B/1 KiB/4 KiB 为 226/218/211/221 µs；D2H 为 235/242/263/224 µs。#23 小包地板复测约 211–252 µs，支持改善可在不含 iter-005 的组合中存在。
- 相对历史约 300 µs，小包典型约 210–260 µs；不能以异常高的 1 B 基线概括普遍收益，也不能称“微基准全线改善”。
- #22 2 MiB H2D/D2H 默认参数为 2942/2590 µs，显式 1 MiB chunk 为 1418/1901 µs。这些不能标成 #23 干净包实测。

### E2E：记录轮态，不给单点总收益

报告将 graph 快态记为相对明文 +5–8%，慢态 +27–31%；同包出现过两态。#23 完整四腿 graph secure ITL 约 15.19–15.49 ms，plain 11.67–11.99 ms。eager 本轮 ITL +12–13%，作为待复核的性能风险保留，不能沿用旧“无可见变化”结论。

报告另称 DONE 中位数快态 60–77 µs、慢态 160–188 µs；同一旧包/Runtime 在慢态窗口也测到 179 µs，支持版本本身不足以解释两态。尚不能定位为设备、Host、合批或驻留。

本地 `secure_dma_small_progress.cc`（与 iter-006 分支无差异）中，DONE.elapsed 起于 SmallHostProgress::Start，止于 Finish；不覆盖此前准备、排队和整个 API/stream 生命周期。因此不能把 DONE 60 µs 与完整微基准 220 µs 相除来证明“合批/驻留”。要解释 ITL，需按 step 关联实际 secure 请求、方向、时序和重叠；中位数差乘调用次数不等于关键路径差。

大 batch 报告稳态开销约 4–12%，但 51.8/222.8 ms 等样本应保留在全样本和尾延迟统计中，不能仅凭偏慢删除。batch 增大可摊薄每步固定项；不代表 batch=1 的慢态问题已解决。

### 对原文的判读订正

1. **规划口径冲突待查。** 原文称当前默认 64 KiB→16×4 KiB、256 KiB→64×4 KiB；本地 iter-006 默认修复后均为单片。需按运行指纹核对阈值、显式 chunk 配置和当轮 SETUP；不能直接把旧 planner 数字套给 #23。
2. **小包路由依据整笔长度和单片条件。** 256 KiB@64 KiB 为 4 片，整笔仍走 large/ring，不能仅凭 chunk=64 KiB 称其恰在 SmallCopy 路由边界。
3. **“结构性下限”无证据。** 约 300→210 µs 是约 30% 降低；残余尚需分阶段计时。原文“10–14 次调用、每次约 250 µs”若按串行相加为 2.5–3.5 ms，与约 300 µs 总耗时不闭合，应核对单位与区间。
4. **噪声不能证明无回归。** 256 KiB@64 KiB 的后续快样本削弱稳定回归的解释，但高方差下应标为“回归未确认”，不能认定缺陷已排除。
5. **同含 iter-005 不保证效应完全抵消。** #22/#21 测的是在该共同背景上的组合增量，仍可能有交互作用；#23 支持干净组合正确性及小包收益，不能替代与 #20 的严格配对。
6. **旧文字失效。** 原文 §五的“分布零重叠”“eager 不可分”“#23 待出包”及历史表单点“+18%”，以晚间双态与 #23 已复测的更新为准。

### 下一步

优先定位 vLLM 进程上下文中的慢态及尾延迟，再对 iter-007 原生 H2D 做同二进制开关配对。记录 API 进入、callback 激活、首次 worker 执行、各控制 DMA/轮询、DONE 和最终 stream 完成，关联 step/request；同时记录 CPU 线程调度、实际 task queue 配置、卡/Context 与请求尺寸。保持现有 acceptance 不变。

用户另述直通测试 TASK_QUEUE_ENABLE=0 两种虚机持平、=1 有约 6% 差距，可作为 Host 队列/调度排查线索，但不是本次双态同源的证据；需独立四格绝对值及相同版本口径验证。


## 合入决定（2026-09-08）

用户批准合入 Runtime/AICPU main。采纳依据为 #23 干净组合正确性通过及小包改善；E2E 快慢态、eager 退化信号和默认分片口径待核对，均保留为后续问题。iter-005 不合入，iter-007 继续独立开发。保留 SmallCopy 阈值开关用于对照与回退。
