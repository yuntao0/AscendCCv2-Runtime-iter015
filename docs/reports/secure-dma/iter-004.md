# iter-004：设备侧密钥流四路交错汇编

状态：**已收到真机 PASS 报告；已作为 AES 基线合入 iter-006**。真机日期：2026-09-07，Ascend950DT，算子包 #20。用户确认包 #20 构建早于 iter-005 推送，为**纯 iter-004**；报告于 2026-09-08 回传并在本地建档。

本页保留报告的测量及来源；本地组合移植与验证单列，不能把包 #20 结果当作 iter-006 的实测。

## 目标与范围

原提案以 iter-002 约 7.1 ms 的 2 MiB H2D 为起点，认为设备串行 AES 执行是主要每字节成本，拟用同一核上的四路独立计数器交错隐藏 AES 指令依赖延迟。改动位于 AICPU `secure_dma_aes_ctr.cc`，不改变 key/nonce、计数器约定、40 B 槽或控制协议；不含 ParallelFor 多核。

每组处理 4 × 16 B = 64 B：

1. 四个计数器为 nonce[12] + BE32(block+0..3)。
2. 15 组轮密钥共享；13 轮 AESE/AESMC 四状态交错，末轮 AESE/EOR。
3. 密钥流与输入在汇编内 XOR 后写出，不足 64 B 的尾段沿用串行路径。

## 实现演化（回传报告）

参考同 ms_kernels 构建/下发路径的 `drop_out_gen_mask_kernels.cc` ARS 四路随机流代码。

| 版本 | 开发机吞吐 | 处理 |
| --- | --- | --- |
| OpenSSL EVP 对照 | 4.84 GiB/s | 同机参照 |
| 四路 intrinsics | 2.94 GiB/s | 报告称编译器交错不足 |
| 早期寄存器约束/C 外循环版本 | 1.31 GiB/s，另有段错/clobber 问题 | 作废 |
| 手写汇编，内存操作数/内部循环/XOR | 4.85 GiB/s | 采纳 |

报告采用 ARS 的内存操作数模式，keys/ctrbase 指针用 volatile 栈槽后由 ldr 读取，循环及指针递增都在 asm 内。v1–v15 预载密钥，v24 保有 nonce 基块，v16–v19 为每组状态，BE32 计数器由 REV 插入 s[3]。

途中发现 v24/nonce 常量部分被状态轮链覆写导致第二组起错误，改为每组从稳定基块重建；报告称 cross4 与 EVP 逐字节互证、含 65/255/257 尾长，宿主原算子套件 24/24。

报告中的“必须照抄 ARS I/O 纪律”记录为该次实现经验。移植仍需按实际编译器核对约束、寄存器/条件码副作用和目标平台，不能仅凭与示例相似就认定汇编接口正确。

## 版本与真机复现

- AICPU 四路汇编：`fe68075`；intrinsics 前身：`934c511`。
- 平台镜像：`c67b947e`；CR #3244；包 #20 SHA：`4da13abcc49358c3`。
- Runtime：不变，隔离树 `runtime-9.1.0-iter002`，库指纹 `fcc28d49a110f37e`。
- 环境：device.env 同 iter-002；E2E 包含 iter-003 M-RoPE 修复。

```bash
# 报告提供的宿主和真机入口；在真机项目根目录执行
cmake -S src/aicpu -B build
cmake --build build
./build/secure_dma_operator_test
bash src/acceptance/scripts/2x_run_device_tests.sh --env src/acceptance/config/device.env
bash src/acceptance/perf/matrix_run.sh
```

本地开发环境的独立验证入口见后文；上面的 installed 路径及包号不代表本地已安装。

## 真机矩阵（原始报告）

单位 µs，median，3 轮；256 KiB/2 MiB c=0 行有两轮区间。尺寸与 c=0 标签沿用原文。**2026-09-08 iter-005 回传已补充 SETUP 证据：64 KiB/256 KiB 默认 16/64 片、2 MiB c=0 为 2 片；不能当单片。** 以下历史测量数值保留。

### H2D

| 配置 | iter-002 | 包 #20 | 报告变化 | native |
| --- | --- | --- | --- | --- |
| 1 B | 569 | 329 | -42%，环境波动 | 17 |
| 512 B | 1728，异常轮 | 333 | -81%，基线异常 | 15 |
| 1 KiB | 550 | 552 | +0.5% | 12 |
| 4 KiB | 332 | 292 | -12% | 22 |
| 64 KiB | 1884 | 1355 | -28% | 24 |
| 256 KiB，c=0 | 3234–3916 | 3617–3667 | 持平 | 28 |
| 256 KiB，c=64 KiB | 1285 | 799 | -38% | 24 |
| 2 MiB，c=0 | 7141–7846 | 1738–2599 | -64～-78% | 59–67 |
| 2 MiB，c=64 KiB | 7810 | 3777 | -52% | 65 |
| 2 MiB，c=1 MiB | 7978 | 3072 | -62% | 65 |

### D2H

| 配置 | iter-002 | 包 #20 | 报告变化 | native |
| --- | --- | --- | --- | --- |
| 1 B | 825 | 326 | -61%，环境波动 | 22 |
| 512 B | 359 | 323 | -10% | 20 |
| 1 KiB | 553 | 571 | +3% | 15 |
| 4 KiB | 309 | 319 | +3% | 16 |
| 64 KiB | 1575 | 1614 | +2% | 18 |
| 256 KiB，c=0 | 4704–5205 | 4655–4841 | 持平 | 22–23 |
| 256 KiB，c=64 KiB | 1330 | 636 | -52% | 23 |
| 2 MiB，c=0 | 7368–8095 | 1741–2325 | -71～-78% | 60–67 |
| 2 MiB，c=64 KiB | 7430 | 2999 | -60% | 67 |
| 2 MiB，c=1 MiB | 6679 | 2359 | -65% | 60 |

报告的测量覆盖与 iter-002 同量：{1 B,512 B,1 KiB,4 KiB,64 KiB,256 KiB,2 MiB}，大尺寸包含 {0,64 KiB,1 MiB} 分片配置，两方向、3 轮 median。native 总体不变；2 MiB native 约 60–67 µs，secure/native 从约 110–140× 降到 26–44×。

### 目标函数：安全与明文的差距

以下为报告原值（四舍五入口径保留），主指标 secure/native，辅指标 secure−native。

| 配置 | H2D 倍数 | H2D 额外开销 | D2H 倍数 | D2H 额外开销 |
| --- | --- | --- | --- | --- |
| 1 B | 19× | +0.31 ms | 15× | +0.30 ms |
| 512 B | 22× | +0.32 ms | 16× | +0.30 ms |
| 1 KiB | 45× | +0.54 ms | 38× | +0.56 ms |
| 4 KiB | 14× | +0.27 ms | 20× | +0.30 ms |
| 64 KiB | 57× | +1.33 ms | 91× | +1.60 ms |
| 256 KiB，c=0 | 128–130× | +3.6 ms | 202–224× | +4.6 ms |
| 256 KiB，c=64 KiB | 33× | +0.78 ms | 28× | +0.61 ms |
| 2 MiB，c=0 | 26–44× | +1.7–2.5 ms | 26–39× | +1.7–2.3 ms |
| 2 MiB，c=64 KiB | 58× | +3.7 ms | 45× | +2.9 ms |
| 2 MiB，c=1 MiB | 47× | +3.0 ms | 39× | +2.3 ms |

## 真机正确性（报告结果）

8 阶段、44 检查、0 失败，三证据 PASS：SEAL=64、EQUAL=0、MODE=ctr_silent_corruption。其语义是 CTR 加解密及明确的无认证行为，不是 GCM 认证通过。

## 轻量 E2E（原始报告）

QUICK=1，in=32/2048 × out=32，1 pass；四象限同一 session，load 15–26，共租户 qemu 在场，M-RoPE 修复已在场。

| 模式 | 输入/输出 | TTFT secure/plain，ms | TTFT 增量 | ITL secure/plain，ms | ITL 增量 |
| --- | --- | --- | --- | --- | --- |
| eager | 32/32 | 178.7 / 174.6 | +2.4% | 114.2 / 110.3 | +3.6% |
| eager | 2048/32 | 188.5 / 182.4 | +3.3% | 115.1 / 110.8 | +3.9% |
| graph | 32/32 | 180.2 / 169.6 | +6.3% | 13.69 / 11.32 | +20.9% |
| graph | 2048/32 | 193.5 / 179.6 | +7.7% | 14.25 / 11.70 | +21.8% |

四条腿 RESULT=SUCCESS，18824 条 SECDMA 记录，无 208920 B 路由。报告称 graph 每步额外约 2.4 ms，从 iter-002 历史 +46–51% 收窄至 +21–22%；跨轮变化中包含 M-RoPE 修复，不能全部归给四路 AES。

## 提案预期、推算与判读

| 项 | 提案预期 | 报告实测或推算 |
| --- | --- | --- |
| 设备 AES 吞吐 | 1.8–2.4 GiB/s | 约 2.3 GiB/s，**由端到端反推** |
| 2 MiB 设备阶段 | 1.1–1.6 ms | 约 0.9–1.0 ms，**差值估算** |
| 2 MiB 总时长 | 5–5.5 ms | 1.74–2.60 ms，报告矩阵观测 |
| 开发机密钥流 | 未单列 | 汇编 4.85 GiB/s，EVP 4.84，微基准 |

原报告将固定成本估为约 300 µs/笔、每片 80–130 µs、每字节 0.45 µs/KB，并认为后续重点是协议往返和提交路径。保留这些估计的来源，不把它们视为独立测得且可直接相加的阶段时长。

### 2026-09-08 判读补充

1. **分片缺陷已定位。** 本地旧 Runtime `67672b621` 默认 chunk=1 MiB 时，64 KiB/256 KiB 实为 16/64 片；当前 iter-006 均 1 片。报告“256 KiB c=0 反常属于 bench 特性，应该固定 c=64 KiB”的结论需要改为先核对 SETUP、修规划器、再重测；64 KiB 也不能预设单片。
2. **不要由残差证明 AES 接近单核上限。** 2.3 GiB/s 是减去约 0.8 ms 其它开销后的反推；真实设备纯 AES 吞吐、阶段重叠和提交/收尾仍待独立计时。
3. **E2E 差值尚未闭合。** 每步 1–2 笔 × 300 µs 只有 0.3–0.6 ms，未解释全部约 2.4 ms；需要实际尺寸、片数、调用数及排队时间线。
4. **微小差别按趋势保存。** QUICK 一次和共享主机负载不提供 1–4% 因果结论。1 B 不走四路核，其改善不记为该核的收益；报告已明确此点。

**2026-09-08 iter-005 回传补充：** 真机报告称已通过 SECDMA SETUP 确认上文旧规划器片数，并确认 2 MiB c=0 也为 2×1 MiB。原矩阵内没有 ≥64 KiB 的单 chunk 行，不能把 c=0 当作多核优化的零改动校验点。包 #21（四路 AES + ParallelFor）正确性 44/0，micro 收益未辨识、E2E 未见可归因增益；并行实际执行状态仍需设备证据，详见 [iter-005](iter-005.md)。这些后续结果不改写本页包 #20 原始观测。

## 合入 iter-006 的本地记录

2026-09-08 用户明确要求“iter004 合入，iter006 基于 iter004”。当前 origin 无 `fe68075` 对象，GitHub commit 查询返回 422。合入以用户提供的完整 diff 为来源，在原始 AICPU 仓 `iter-006` 上移植同一四路算法，保留 SmallCopy；这是**代码移植提交**，不是原 SHA 的 Git cherry-pick。

移植需要保留 device/AArch64 条件编译、其它后端、尾段和原地操作，并显式声明条件码等 asm 副作用。组合版本尚无新真机报告。本地合入提交：`e7b13850a37e2fe3a1608be126ccc83a386ff317`（AICPU `iter-006`）。

## 原报告工件

- 包 #20：`4da13abcc49358c3`，CR #3244。
- 2x：`artifacts/20260907T132535Z-*`。
- 矩阵：`perf/results/matrix/20260907T132615Z`；对照 `20260907T094700Z-iter-002`。
- E2E：`/tmp/opencode/e2e_itr4_{eager,graph}_{s0,s1}.{json,log}`。
- 互证：`/tmp/opencode/cross4.cc`、`ossl4.o`、`neon9.o`。
- 用户同时提供 `fe68075` 的单文件完整 diff（+222/-47，相对 intrinsics 前身）。本地移植后的源码与本地 Git diff 是可追溯产物，不能用新 diff 冒充原提交原件。

## 2026-09-08 本地移植验证

实现与报告算法一致的四路计数器/轮交错/XOR 循环，因原对象不可获取，不声明逐字复制或原提交祖先关系。适配点：

- 仅 `SECURE_DMA_DEVICE_BUILD && __aarch64__` 选择四路 head，其余架构/Host 保留原分支。
- 全部输入为内存操作数，keys/ctrbase 为 volatile 指针栈槽；固定寄存器列表、`memory` 和 `cc` clobber 显式声明。ISA 由共享 CMake manifest 的 `-march=armv8-a+crypto` 提供。
- 用局部宏展开 13 轮重复序列；末轮四次 AESE 后四次 EOR，保持四条独立链及相同密文。尾段从 head/16 的真实块号续接。
- 未更改 SmallCopy、legacy 协议、nonce 生成、密钥绑定或 Runtime Host AES。

验证结果：

| 检查 | 结果 | 口径 |
| --- | --- | --- |
| 原 CTR 跨后端向量 | 移植前后均 103 项通过 | OpenSSL 对实际 ARM 后端 |
| 新 OpenSSL 差分 | 6003 检查，0 失败 | KAT、多密钥/nonce、64 B 边界、跨计数器进位、非对齐和原地、保护区及拒绝参数 |
| AICPU `-O0/-O2/-O3` | 每种 4/4 CTest 通过 | 原三个真实入口测试加可选差分 |
| AICPU UBSan | 4/4 通过 | 不覆盖内联汇编内部访存，由差分/保护区辅助检查 |
| x86 AES-NI / Host OpenSSL 分支 | `-Werror` 编译通过 | 编译兼容性，不是 x86 完整 AICPU 执行 |
| Runtime 普通/UBSan | 14/14、14/14 通过 | 实际状态机配对；其共享 crypto 使用 Host OpenSSL，真实四路后端由上述 AICPU 测试覆盖 |
| 独立审查 | 无新增缺陷 | 另检查 `-O0/-O3` 生成汇编的栈槽、基址寄存器和保存规则 |

### 本地微基准（Apple M5，不是 950DT）

AppleClang 17.0.0（clang-1700.6.4.2）、arm64-apple-darwin25.6.0，C++17、`-O2 -Werror`，同一 cipher benchmark。预热 16 次，每尺寸 5 个聚合样本，取每次调用时长的中位值；固定测试密钥/nonce，涵盖每次调用的密钥展开。吞吐单位 **MiB/s**。

| 长度 | 原串行 | 四路移植 |
| --- | --- | --- |
| 64 B | 334.39 | 339.00 |
| 4 KiB | 6916.68 | 8635.91 |
| 64 KiB | 9477.86 | 13522.08 |
| 1 MiB | 9757.46 | 13931.72 |

保留程序输出：[移植前](data/2026-09-08-macos-ctr-before.csv)、[移植后](data/2026-09-08-macos-ctr-after.csv)。没有使用墙钟性能阈值作为测试断言；这些本地微基准不能替代包 #20 或 iter-006 的板端测量。

```bash
# 在 AICPU 仓根目录执行；默认无需 OpenSSL，差分目标需主动开启
cmake -S . -B /tmp/iter004-check \
  -DCMAKE_CXX_FLAGS="-O2 -Werror" -DSECURE_DMA_CTR_DIFFERENTIAL_TESTS=ON
cmake --build /tmp/iter004-check -j4
ctest --test-dir /tmp/iter004-check --output-on-failure
/tmp/iter004-check/secure_dma_ctr_differential_test --benchmark
```

原始本地构建目录：`/tmp/ascend-iter004-aicpu-after-{o0,o2,o3,ubsan}`。Linux GCC/CANN 整库及 950DT 组合性能尚未验证。

本地代码定位：AICPU `e7b13850a37e2fe3a1608be126ccc83a386ff317`，生产改动为 `ms_kernels/src/secure_dma/secure_dma_aes_ctr.cc`；相对来源分支的核差异用 `git show e7b13850a37e2fe3a1608be126ccc83a386ff317 -- ms_kernels/src/secure_dma/secure_dma_aes_ctr.cc` 查看。
