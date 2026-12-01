# iter-003：M-RoPE 位置缓冲全量拷贝切片化

状态：**已收到真机报告，上游修复采纳**。报告实验日：2026-09-07；本地建档：2026-09-08。定位与 patch 归属 **yuntao**。本页保存回传结果及机制，不声称在本地重跑真机或修改了 vllm-ascend。

## 目标、基线与修复

vLLM V1 `_prepare_inputs` 每个调度步整块拷贝 `(3, max_num_batched_tokens)` 的 M-RoPE int64 持久缓冲。报告配置为 `(3, 8705)`，每步 208920 B；decode 调度 1 token 时有效数据仅 `3 × 8 = 24 B`。batch=2 时仍为一笔 208920 B/步，符合固定持久缓冲的特征。

yuntao 通过 monkeypatch 抓栈定位 `model_runner_v1.py:1111`，修复对齐同函数 xdrope 分支，只搬调度切片；核读取范围不变：

```python
self.mrope_positions.gpu[:, :total_num_scheduled_tokens].copy_(
    self.mrope_positions.cpu[:, :total_num_scheduled_tokens], non_blocking=True)
```

- vllm-ascend：`531b925`，基于 v0.23.0 `5cb98ca`，editable 安装。
- diff：`vllm_ascend/worker/model_runner_v1.py`，7 insertions / 2 deletions。
- CTR 复测：Runtime iter-002 树 + 算子包 #19，device.env 同 iter-002。
- 外部 GCM 测试：包 #18，FULL_DECODE_ONLY，Qwen3.5-MoE，yuntao 实测。

## 复现入口（真机报告提供）

```bash
git -C /home/zhf/AscendCCv2/src/vllm-ascend/vllm-ascend show 531b925 --stat
MODE=graph QUICK=1 MAX_TOKENS=32 ASCEND_SECURE_MEMCPY=1   python -u /home/zhf/AscendCCv2/src/acceptance/perf/e2e_bench.py out.json
```

环境：ASCEND_HOME_PATH 等 4 项固定到 `/home/zhf/AscendCCv2/installed/cann-9.1.T560`；LD_LIBRARY_PATH 前插 RUNTIME_INSTALL_PATH/lib64，遵守报告 827 §1。上面的命令依赖真机已有 device.env 和安装树，不是 macOS 本地执行入口。

## 原报告观测：GCM 栈

| 指标 | 修复前 | 修复后 | 变化 |
| --- | --- | --- | --- |
| decode 吞吐 | 10.10 tok/s | 42.84 tok/s | 4.2× |
| 单条 208920 B 安全拷贝 | 71.5 ms（70.7–74.4） | 该尺寸路由消失 | -100% |
| 占 decode 步安全成本 | 86%（4.58 s / 5.46 s） | 该项消失 | -100% |
| 图模式 ITL 劣化，相对明文 | +84–94 ms | 约 +15 ms | 收敛约 5/6 |
| 安全传输字节 | 未给绝对值 | 未给绝对值 | -92% |
| bit-exact 对明文 | 未单列 | PASS | 输出逐位一致 |

这些数字来自 yuntao 外部报告；本地未取得其原始逐轮样本。

## 原报告观测：CTR 栈

QUICK=1，in=32/2048 × out=32，1 pass。graph 前测 19:01/19:13，后测 20:12。

| 指标 | 修复前 | 修复后 | 变化 |
| --- | --- | --- | --- |
| graph ITL，in=32 | 13.01 ms | 12.89 ms | -0.12 ms |
| graph ITL，in=2048 | 13.41 ms | 12.84 ms | -0.57 ms |
| graph TTFT，in=32/2048 | 156.4 / 167.9 ms | 163.5 / 175.3 ms | +4–5% |
| eager ITL，A/B 21:00 | 111.9 / 116.1 ms | 110.7 / 117.4 ms | ±1.5% |
| eager TTFT，A/B 21:00 | 171.2 / 193.6 ms | 153.0 / 194.6 ms | 未据此归因 |

eager 使用同包装脚本背靠背、切换 model_runner_v1.py 实现；PRE=NPU4、load 25.2，POST=NPU5、load 16.8。报告将约 110–117 ms 的绝对值高于早前静默机约 96 ms 归因于共租户主机负载，并报告 eager 对此修复不敏感。

### SECDMA 路由证据

两次 graph 运行全程 ROUTE 行统计：

| 项 | 修复前 | 修复后 |
| --- | --- | --- |
| len=208920 传输 | 138 条 | 0 条 |
| decision=secure 总数 | 2827 | 2689（恰少 138） |
| 安全路径总字节 | 33.2 MiB | 5.7 MiB（-83%） |
| M-RoPE 占安全字节 | 82.7% | 0% |

报告解释：切片 `(3,1)` 非连续，改走同步拷贝，按已有 sync 明文放行规则不产生 SECDMA 记录；这笔拷贝仍逐步执行。该边界与 4 MiB attention mask 同类，来自设计 820 §9.2。RESULT=SUCCESS 与 yuntao 的 bit-exact 验证的是业务输出。

### 作废运行及环境教训

20:36–20:56 的 4 次 eager 单跑作废。报告核实两项原因：

1. 共租户 qemu 使主机 load 25–41，CPU 发射主导的 eager 数字漂移至 96–207 ms。
2. 快速包装脚本漏了隔离树 LD_LIBRARY_PATH 前插，实际加载 stock runtime，出现 `secure memcpy is enabled but could not be armed`；曾被误诊为 taskset/设备故障。

保留原始作废原因，后续复现先记录实际加载库指纹。报告称最终 eager A/B 和较早 graph 两轮可信；本地未据此赋予统计置信区间。

## 原报告机理与决策

原报告认为同一条 204 KB 拷贝在 GCM 下约 71.5 ms、CTR 下约 0.3–0.7 ms，所以 GCM E2E 4.2×与 CTR 仅改善约 1–4% 并不冲突。修复属于上游减少无用数据搬运的工程改进；CTR 主线继续优化每笔固定控制开销。

修复保留，归属不变。无需为这次本地建档修改真机 acceptance。

## 2026-09-08 本地判读补充

- 这次变化同时包含**208920 B→24 B**及**退出安全路由**，不能当作相同加密覆盖下的单纯字节优化。bit-exact 不证明剩余切片仍加密；同步明文是已知实现范围，当前未改该决策。
- 原 Runtime `67672b621` 的真实 PlanTransfer 默认会将 208920 B 分成 **52 片**；iter-006 修复后为 1 片。若真机采用同段规划器，原开销中还包含误分片，需查 SETUP，不能仅概括为“204 KB 与小包成本相同”。
- QUICK=1、1 pass 和 NPU4/NPU5 的负载差异不足以确认 1–4% 的因果效应。现有小幅变动按报告趋势保留，后续补同卡交错重复测量。
- 下一轮 E2E 对比固定此上游补丁，让 AES/资源复用/协议变化分别归因。

## 原始工件定位

- patch：`/home/yuntao/mrope-fix-report/0001-*.patch`
- GCM 报告：`/home/yuntao/mrope-fix-report/204kb_mrope_copy_fix_report.html`
- CTR 前测：`/tmp/opencode/e2e_ctr.json`、`e2e_ctr_graph.json`
- CTR graph 后测：`/tmp/opencode/e2e_ctr_mrope.json`，路由证据在其 `.log`
- eager A/B：`/tmp/opencode/e2e_ctr_eager_PRE.json`、`e2e_ctr_eager_POST.json`

以上均为真机路径，本地未下载，不能按本地文件打开。
