# iter015 设备验证准备

本目录仅准备面向测试环境的公开ACL接口探针。按用户“本机不进行测试”的要求，新增探针未在本机编译或执行；不能把它当已通过的设备测试。Runtime/AICPU主机记录见 [iter015报告](../../docs/reports/secure-dma/iter-015.md)。

## 在测试环境构建

在已安装匹配Runtime/AICPU的Linux/CANN环境执行，以下是待执行命令：

```bash
cmake -S tests/secure_dma_device -B /tmp/iter015-probe -DCANN_ROOT=/path/to/cann
cmake --build /tmp/iter015-probe -j4
```

可用ACL_INCLUDE_DIR、ACL_LIBRARY显式指定安装路径。先用ldd及实际加载映射核对libascendcl.so、libruntime.so；记录双仓提交、产物SHA、驱动/CANN/AES后端身份。算子库须同时包含全部六个新导出及匹配op-info，不能混装014。

## 探针计时边界

参数：`--device N --bytes N --samples N --warmup N --direction h2d|d2h --mode sync|async --host pinned|pageable`。每个进程单一组合；成功时stdout输出注释元信息与`sample,elapsed_ns`原始CSV，stderr输出p50/p95/p99（nearest rank）及最终明文校验结果。错误退出2，不交付成功样本。仅在有完成证明时显式释放资源；提交/等待错误不主动释放可能仍被Device使用的缓冲，进程退出由Driver清理。

- sync计时包含公开aclrtMemcpy的完整调用。
- async计时包含aclrtMemcpyAsync及紧接的aclrtSynchronizeStream，覆盖Host交付尾部；不能解释为纯提交耗时。
- 初始化、预热、最终一次数据校验及资源释放在计时区间外。Device/Host初值区分源与目的，以发现完全未执行的数据搬运；探针不是逐笔故障/完整正确性套件。
- pinned使用aclrtMallocHost；pageable使用malloc。pageable async可能沿既有装饰器转为安全同步，必须另列，不能混入pinned async结果。
- 总开关、key、fast/profile及阈值均由测试环境显式设置；探针不覆盖它们，不打印密钥。每次改配置用新进程，避免Context冻结造成误对照。

例：在目标测试环境中已配置保护key和配套加载路径后执行：

```bash
ASCEND_SECURE_MEMCPY=1 ASCEND_SECURE_DMA_OPERATOR=fast ASCEND_SECURE_DMA_LOG=error \
  /tmp/iter015-probe/iter015_memcpy_probe --bytes 65 --samples 1000 --warmup 100 \
  --direction d2h --mode async --host pinned > /path/out/015-d2h-65.csv
```

长度矩阵至少1/15/16/17/63/64/65、256、4KiB、16KiB、64KiB、1MiB、16MiB及阈值两侧；两个方向、两种Host内存与sync/async分开记录。使用交替配对多轮，保留全部原始样本及CPU/QoS/设备负载环境。

## 实际验收还缺什么

本探针只测公开接口到Host交付的总延迟，不输出或推算Device开始、Device完成、Host AES分段时间、轮询次数和Driver调用数。后者需独立trace/阶段测量；profile算子单独运行，不混入正式fast样本。不得从本工具总延迟伪造这些分解。

完整产品构建、图回放/大包/取消/销毁/错误组合等正确性仍需真机套件；不能用本目录的简单eager探针代替。冻结acceptance只读：其2x脚本要求Ascend950、device.env和已安装产物，仍支持旧chunk参数；其secure_dma_bench的chunk sweep和DONE/SHIP拟合假设不适用015，不能直接采信。只复用已审查兼容的公开Memcpy/模型用例，保留原证据，不能因旧解析器不认识新名字就宣告产品失败。

主指标仍为同推理工况的TPOT：014/015必须相同完整保护范围；007如果同步/EX接口未保护，原始TPOT标为历史参考，并另外比较007已保护小包路径。不能通过关闭015同步保护对齐数字。图、大包与混合负载性能单列，不能替代eager小包TPOT验收。没有真机数据就保持pending，不宣称性能修复。
