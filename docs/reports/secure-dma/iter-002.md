# iter-002 报告档案

来源：用户于 2026-09-07 提供的真机报告；归档于 2026-09-08。以下保留原报告内容，仅统一换行。原报告的测量属于包 #19，本地没有独立重跑真机。

## 2026-09-08 判读补充

- 原报告的矩阵数字与阶段分解分别保留；“每字节 2.6 µs/KB”与“固定/每 chunk 占 2 MiB 的 >80%”不能同时直接成立；250 µs/chunk 和后文 22 µs/chunk 也不是同一估计。
- WAIT device-done 是 Host 的剩余等待窗口，不能直接当作纯 AES 内核计时。perf CPU 样本不能单独证明流同步发生在设备终态之后。
- 默认短拷贝误分片已在 iter-006 修复。旧函数默认配置下 64 KiB=16 片、256 KiB=64 片；原矩阵“c=0/不分块”须核对真实 SETUP。
- CTR 的大块改善和 44 检查零失败保留为报告观测；协议、CPU、AES 的精确占比仍需一致时间线验证。

**2026-09-08 iter-005 回传补充：** 用户报告已核对真机 SETUP，64 KiB 默认 16×4 KiB、256 KiB 默认 64×4 KiB、2 MiB c=0 为 2×1 MiB，与本地旧规划器探针吻合。以下原文“不分块”表头仅为历史标签；原矩阵没有 ≥64 KiB 的单 chunk 行，不能用这些行验证单片不受 ParallelFor 影响。详见 [iter-005 的 SETUP 订正](iter-005.md#setup-纠正c0-是默认规划不是单-chunk)。

---

# iter-002:CTR 数据平面(硬件 AES)——对比 iter-001 GCM 基线

日期:2026-09-07 | 设备:Ascend950DT(NPU 6) | 模式:deployed(**iter-002 CTR 栈**,包 #19)

## 一、复现(仅凭 commit 与入口命令)

```bash
git -C src/rt_main     checkout 67672b62   # runtime 上游 iter-002:OpenSSL AES-256-CTR(本地 iter-002-local 同 hash)
git -C src/aicpu       checkout 2494b0c    # aicpu 上游 iter-002:硬件 AES-256-CTR(NEON)
git -C src/acceptance  checkout 66f4c96    # acceptance 本地主线(CTR 适配 stage7/evidence/perf 路径)

# 环境与包:827 §1/§4;ops 包 #19(SHA 2183e83fcee775fb,CR #3244 patchset 92a554ca);
#   runtime 隔离树:installed/secure-memcpy/runtime-9.1.0-iter002(version.cmake 本地钉 9.1.0,未提交)
#   device.env: RUNTIME_INSTALL_PATH=.../runtime-9.1.0-iter002/cann/aarch64-linux

# 入口命令
bash src/acceptance/scripts/2x_run_device_tests.sh --env config/device.env --no-build   # 判据见 §四
bash src/acceptance/perf/matrix_run.sh iter-002                                          # ~22 秒
```

环境指纹:隔离树 libruntime_v201 = `fcc28d49a110f37e`(EVP_aes_256_ctr 在库,EVP_gcm=0,链接 libcrypto)
· ops 三件套 = `f99505a6/274e01a8/22933fd4`(包 #19,`2183e83fcee775fb`)· bench RPATH → iter002 树

## 二、数据(median us;括号内 = 上轮 GCM 值)

### H2D(宿主→设备)

| 大小 | 明文 | 加密(不分块) | 加密@64KB 分块 | 加密@1MB 分块 |
|---|---|---|---|---|
| 512B | 12 | 1728(GCM 1941) | — | — |
| 1KB | 11 | 550(GCM 3152) | — | — |
| 4KB | 14 | 332(GCM 3920) | — | — |
| 64KB | 21 | 1884(GCM 24957) | — | — |
| 256KB | 23 | 3234(GCM 91360) | **1285**(GCM 98000) | — |
| 2MB | 61 | 7141(GCM 873163) | 7810(GCM 754659) | 7978(GCM 876733) |

### D2H(设备→宿主)

| 大小 | 明文 | 加密(不分块) | 加密@64KB 分块 | 加密@1MB 分块 |
|---|---|---|---|---|
| 512B | 24 | 359(GCM 2854) | — | — |
| 1KB | 12 | 553(GCM 1113) | — | — |
| 4KB | 13 | 309(GCM 2717) | — | — |
| 64KB | 21 | 1575(GCM 25099) | — | — |
| 256KB | 24 | 4704(GCM 90867) | **1330**(GCM 97770) | — |
| 2MB | 61 | 7368(GCM 872030) | 7430(GCM 754468) | 6679(GCM 872578) |

### GCM → CTR 提升倍数(同配置同方向)

| 场景 | GCM | CTR | 提升 |
|---|---|---|---|
| 2MiB 不分块 H2D | 873ms | 7.1ms | **122×** |
| 256KB 不分块 H2D | 91ms | 3.2ms | **28×** |
| 4KB H2D | 3.9ms | 0.33ms | **12×** |
| secure 吞吐(2MiB) | 0.0027 GiB/s | 0.27 GiB/s | **100×** |
| 一轮矩阵耗时 | 299s | 22s | **13.6×** |

明文吞吐不变:2MiB native 28-32 GiB/s(两轮一致)。

### 算法规格

**AES-256-CTR**(256 位密钥 / 128 位分组/计数器),不是"CTR-128"(后者= AES-128 密钥)。
代码锚:宿主 `EVP_aes_256_ctr()`;设备 `key[32]` + 15 组轮密钥(14 轮)NEON `vaeseq/vaesmc`;计数器 = 12B nonce + 4B 大端块号。

## 二·五、目标函数:CTR 与明文的差距(优化要缩小的量)

**目标 = secure/native 倍数 → 1**(主指标),绝对开销(secure − native)为辅。

| 大小(H2D) | 明文 | CTR | 倍数(距离目标) | 绝对开销 |
|---|---|---|---|---|
| 512B | 12 | 1728 | 145× | +1.72ms |
| 4KB | 14 | 332 | 24× | +0.32ms |
| 64KB | 21 | 1884 | 92× | +1.86ms |
| 256KB(不分块) | 23 | 3234 | 141× | +3.21ms |
| 2MB(不分块) | 61 | 7141 | **117×** | **+7.08ms** |

差距分解(矩阵拟合):

| 分量 | 量级 | 性质 |
|---|---|---|
| 固定地板(每笔) | ~300-570us(1 字节笔实测 568/825) | 握手 + 提交/确认往返 → 协议优化对象 |
| 每 chunk | ~250us(256KB@64KB=4 chunk 推算) | EVP 上下文构造 + ring 往返 → 可复用/合并 |
| 每字节 | ~2.6us/KB(≈0.38GiB/s) | 两端 AES 本体 + 搬运 → 已硬件/库化,接近当前实现上限 |

结论:目标函数当前由**固定地板与每 chunk 项主导**(2MiB 的 7.1ms 里二者合计 >80%),每字节项已不是主要矛盾——下一轮优化对象是协议往返与 EVP 上下文,而非密码算法本身。

## 三、Profile:2MB 为什么比 4KB"更慢"(不出新算子的实测分解)

**先回答问题**:2MB 的加密/native 倍数(117×)比 4KB(24×)差,不是加密实现变差,而是
**随字节数线性增长的项**(设备侧 AES + 未打点的宿主伸缩)在 4KB 时被固定地板掩盖、在 2MB 时暴露。
逐项实测(ASCEND_SECURE_DMA_LOG=trace,单笔 2MiB H2D,2×1MiB 分块):

| 阶段 | 2MiB | 折算 | 4KiB 对照 | 性质 |
|---|---|---|---|---|
| SEAL(宿主 OpenSSL 加密) | 0.39ms(198+196us/1MiB chunk) | 0.2ms/MiB | 8us | AES-NI,~5GiB/s,快 |
| SHIP(DMA 提交) | 0.54ms | 0.27ms/MiB | 10us | 快 |
| 握手(device-up) | 0.21ms | 固定 | ~10us | 固定 |
| WAIT device-done(设备侧执行尾段) | 2.85ms | ~1.4ms/MiB | 0.10ms | **设备 NEON AES,~0.6GiB/s——最大单项** |
| 未打点宿主伸缩(提交路径/ring/轮询) | ~3.6ms | ~1.8ms/MiB | ~0.23ms | trace 不可见,估算 |
| **合计** | **12.92ms(trace)/ 7.80ms(info)** | | 0.36ms | |

**观测者效应(重要)**:trace 级 13.41ms vs info 级 7.80ms —— **打点本身拖拽 ~5.6ms**
(DrainTrace 经 transport 拉取 trace buffer,随 buffer 大小伸缩)。因此:
- 性能数字一律以 **info 级**为准(matrix 7.14ms 中位与此一致);
- trace 级只用于**结构分解**(各阶段相对量),其绝对值含 ~5.6ms 观测税。

**分解结论(2MiB info 级 ≈7.8ms)**:
- 设备侧执行 ≈3.3ms(WAIT 2.85 + 与宿主 SEAL/SHIP 重叠 ~0.45)——**每字节最大项**(~1.6ms/MiB,
  比宿主 AES 慢 ~8×,比 native DMA 慢 ~50×)
- 未打点宿主伸缩 ≈3.6ms——第二疑点(提交缓冲、ring 写、轮询粒度),本层无打点只能差值估算
- 宿主加密+DMA+握手 ≈1.1ms——已不是矛盾

**为什么 4KB 显得"快"(24×)而 2MB"慢"(117×)**:4KB 总量 0.36ms 里 ~0.3ms 是固定地板
(与字节无关),加密本身只占 ~18us——地板稀释了倍数;2MB 时固定地板仅占 4%,随字节增长的
设备 AES(1.4ms/MiB)与未打点项(1.8ms/MiB)成为主体。两轮数据自洽:每 MiB 加密代价
(3.5ms/MiB)≈ 设备 1.4 + 未打点 1.8 + 宿主 0.4。

**perf 实锤(perf record 采样,无新包)**:

| CPU 热点 | 占比 | 位置 |
|---|---|---|
| rtStreamSynchronize → gettimeofday 忙轮询 | **48.2%+5.0%+0.8%** | aclrtSynchronizeStreamImpl 的等待循环(读时钟自旋) |
| pthread 锁(rwlock/mutex) | ~16% | 与 RT_RECYCLE_6(runtime 回调线程)竞争 |
| RT_RECYCLE_6 线程自旋 | ~15.7% | runtime 后台线程全程空转 |
| rtMemcpyAsync(引擎等待+提交) | **仅 0.45%** | 引擎 ctrl 块轮询是轻量的 |

**机理修正与两个问题的回答**:

1. **为什么跟 stream 有关**:安全拷贝以 AICPU 任务下发到用户流上,完成观测有两条轮询路径——
   引擎轮询控制块 deviceDone([SECDMA] WAIT device-done,在 rtMemcpyAsync 内,CPU 轻)与
   调用方 rtStreamSynchronize 等流空闲(忙轮询读时钟,CPU 大头)。等待的实现方式就是
   "读时钟+查状态"的自旋,所以 profile 全是 gettimeofday。

2. **为什么与等待 device 不重叠**:
   - rtStreamSynchronize 等的不是设备算数据,而是**设备 Done 标志之后的任务收尾记账**
     (deviceDone 置位=算子写完数据;流任务完成记账滞后于它)——这段自旋发生在
     设备执行结束**之后**,串行追加,与设备 AES 无重叠;
   - 引擎等待窗口内的自旋与设备执行**墙钟重叠**(已计入 WAIT 2.85ms),但它是 CPU 纯浪费;
   - 未打点墙钟(~3.6ms)的主体在 **WAIT 之前的提交路径**(参数缓冲/ring 写/ioctl),
     同样串行在设备开始之前。
   - 修正:前文把"未打点 3.6ms"整体当作独立加项不严谨——其中等待窗口内的自旋部分
     墙钟已计入 WAIT,独立的墙钟加项是提交路径与 stream 收尾两段。

**不出新算子的可行深挖**(按需):①WAIT device-done 起点前的设备并行度(调整 SEAL/SHIP 顺序
的 A/B);②chunk 数扫描的每 chunk 边际(2×1MiB vs 32×64KB 总时长差 ~670us → 边际 ~22us/chunk,
非瓶颈);③info/trace 差值随 buffer 配置的变化(定位 DrainTrace 占比)。要拆设备 AES 内部
(key 扩展/CTR 体/写回)必须打点重出包。

## 四、验收(同栈)

2x 全套件 **8 阶段 44 检查 0 失败** + 三证据 PASS
(SEAL=64 EQUAL=0;auth_keys_differ 按 CTR 语义=stage7-PASS,MODE=ctr_silent_corruption)
工件:`artifacts/20260907T*iter002-ctr-v2`;runner 源=acceptance 66f4c96(rpath→iter002 树)

## 五、分析

1. **AES 瓶颈坍缩确认**:iter-001 结论"97% 在两端软件 AES"→ 两端分别换 OpenSSL(宿主)与硬件指令(设备)后,2MiB 加密开销 873ms→7.1ms(**122×**),与两端实现替换的预期量级一致。
2. **新瓶颈=固定往返**:单笔地板 ~300-570us(握手 + slot 提交/确认往返),512B-4KB 场景 100% 是它;继续优化方向=协议往返合并(多 chunk 单握手)/提交路径瘦身。
3. **大块残余 47-141×**:2MiB secure 7.1ms vs native 0.06ms——残余=每 chunk EVP 上下文构造+设备 AES+ring 往返;EVP_CIPHER_CTX 每次 new/free 值得复用(下轮候选)。
4. **分块策略需按算法重调**:CTR 下 256KB 强烈受益(3×),2MiB 中性——GCM 时代的分块结论全部作废,`ASCEND_SECURE_DMA_CHUNK` 默认值应重估。
5. **安全语义变更已固化**:CTR 无 tag→无认证、错 key 静默污染(stage 7 改写为数据证明);对"防篡改"需求的满足度下降,属 iter-002 设计取舍(性能优先),已在 runner 注释与本报告记录。

## 六、结论

- CTR 栈端到端点亮:2x 44/0(适配后)+ 矩阵全绿,**一轮矩阵 299s→22s**(13.6×,吞吐提升的连带收益)。
- 加密代价从"不可用级"(12000×)降到"可优化级"(47-141×,绝对值 2MiB 7.1ms)。
- 下一步候选:①EVP 上下文复用(大块);②协议往返合并(小包);③chunk 默认值重调(256KB 档);④GCM→CTR 安全取舍的用户确认留档。
