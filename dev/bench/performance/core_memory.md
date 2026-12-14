# 核心内存基准

在仓库根目录运行 `python tools/measure_performance.py --profiles core_memory --report out/core_memory.json`。
加 `--smoke` 只检查可执行性。对照同一构建环境的完整报告时使用 `--baseline` 和 `--check`。
保留每轮样本并检查离散度，避免在高负载共享机器上依据单轮结果定阈值。

- heap_pairs 的后缀是线程数。计时开始前创建线程并预热，以最后一个工作线程完成为准。
  固定尺寸每次分配、访问首尾字节、释放。mixed 在 8 至 4096 字节间轮换 64 个活动块。
  每线程校验累加和。吞吐单位为每秒分配与释放对数。
- container_churn 的后缀是元素数或页数。Object 和 Set 测逐项移交并释放原对象，验证指针和值。
  trim 测每页 8 槽、重置后保留全部空页时一次裁剪至零的成本。结果为每次完整操作的微秒数。
  小规模会重复多次，只累计操作本身的耗时，构建、填充和预留不计入。

这两个基准使用当前单头接口。旧版 MEMORY_POOL_BENCH_20260316.md 中同名程序的参数与口径只适用于历史提交。
可用 `size` 分别检查 heap_pairs、container_churn 的 text、data 和 bss，比较时固定工具链和链接选项。
