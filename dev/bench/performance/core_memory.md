# 核心内存基准

在仓库根目录运行 `python tools/measure_performance.py --profiles core_memory --report out/core_memory.json`。
加 `--smoke` 只检查可执行性。对照同一构建环境的完整报告时使用 `--baseline` 和 `--check`。
保留每轮样本并检查离散度，避免在高负载共享机器上依据单轮结果定阈值。

- heap_pairs 的后缀是线程数。计时开始前创建线程并预热，以最后一个工作线程完成为准。
  固定尺寸每次分配、访问首尾字节、释放。mixed 在 8 至 4096 字节间轮换 64 个活动块。
  private64 使用独立额度，shared64 共享同一额度，分配尺寸与 heap64 相同。
  额度创建、进入和退出不计时，完成后检查峰值、活动请求和拒绝数。
  每线程校验累加和。吞吐单位为每秒分配与释放对数。
- container_churn 的后缀是元素数或页数。Object 和 Set 测逐项移交并释放原对象，验证指针和值。
  trim 测每页 8 槽、重置后保留全部空页时一次裁剪至零的成本。结果为每次完整操作的微秒数。
  小规模会重复多次，移交和裁剪计时均排除准备工作。另在 observations 的
  pool_build 字段记录建池时分配全部槽的平均微秒数。每页 8 个 64 字节槽，
  不写入用户数据，不含 Reset 和 Trim，也不区分底层分配器的首次与重复分配。

这两个基准使用当前单头接口。旧版 MEMORY_POOL_BENCH_20260316.md 中同名程序的参数与口径只适用于历史提交。
可用 `size` 分别检查 heap_pairs、container_churn 的 text、data 和 bss，比较时固定工具链和链接选项。

## 堆驻留诊断

在仓库根目录单独编译运行。Linux 链接时增加 `-pthread -lm`，文件名按平台调整。

```sh
gcc -std=c11 -Wall -Wextra -Werror -O2 dev/bench/bench_heap_residency.c -o out/residency.exe
out/residency.exe
out/residency.exe classes
```

默认分配 65,536 个 64 B 块。classes 对每档分配 32 块。每次独立进程包含两轮峰值和全释放，
最后等待原生线程彻底退出。各静止点校验活动、线程缓存和中央链槽数之和等于全部槽数。
span_bytes 为仍在堆中的整页请求字节，含页头和对齐余量。idle 和 exit 的页均无活动对象，
部分空闲槽仍可能被线程缓存引用。backing_bytes 是累计请求量，不代表 RSS。
本探针不加入库，不支持与其他分配线程并行读取。

`out/residency.exe handoff` 让 8 个原生线程依次执行两轮全尺寸负载，每个已完成的线程
保留缓存并等待后续线程结束。任一时刻只有一个线程访问堆。比较默认编译和增加
`-DXRT_HEAP_CACHE_BYTES=262144` 的构建，最后一个 idle2 样本报告全部线程的合计值。
退出后验证所有槽回到中央链。

## 复现配置对照

运行 python dev/bench/measure_heap_profiles.py --rounds 5 --report out/heap.json。
依赖 GCC 和 GNU size，可用 --cc 和 --size 指定工具。三种配置分别构建，驻留量
记录完整波次，吞吐与快照延迟预热一轮后交替正反序执行。--smoke --rounds 1 只用于检查。
报告的 single 与 handoff 数组分别为单线程和八线程的槽位及底层字节数。exit 为线程退出后，trim 为显式调用
xrtHeapTrim 后的采样，此时应已归还全部 span。此处测量分配器后备量，不等同进程 RSS。
bytes 为 transfer 探针可执行文件的字节数。median 中 handoff 是跨线程交接速率，
stats_same 和 stats_mixed 为分配释放对/秒，p99_same 和 p99_mixed 为快照微秒数。

单独编译 dev/bench/bench_budget_contention.c 可测共享额度 1、2、4、8、16 线程。
每线程完成 32,768 对操作，周期校验快照。输出进程 CPU 毫秒、单对 P99 和最大微秒、
最慢线程完成毫秒。计时开销计入结果，低于 Windows CPU 计时粒度可能读到零。
无逐次计时的吞吐用 bench_memglobal_small.c 对比。

## 引用计数和内部锁

单独以同样的编译参数构建 dev/bench/bench_core_sync.c。read 测纯引用读，pair 测持有
初始引用期间的成对 retain 和 release，lock 在同一把内部锁下更新共享计数器。每次运行校验
剩余引用和总次数。每个线程采样 256 次锁等待，输出 P99、最大值和最早至最晚线程完成时间差。
这些延迟以微秒计。cpu_seconds 包含等待线程完成的成本，Windows 短样本可能低于计时粒度。
固定编译器及机器，预热后至少重复五次。吞吐、尾延迟和 CPU 开销应分别比较。

## 跨模块对照

在同一机器上串行运行 `python tools/measure_performance.py --profiles core_paths --report out/paths.json`。
使用相同编译器和输入，预热后比较原始样本、中位数和离散度。另用 size 对照程序分段。
加 `--smoke` 只检查入口，不作为性能基线。

- core_paths 对 65,536 个预建整数值测顺序建表、共享副本首次写入和原表乱序移交。
  检查原对象地址、计数及共享副本隔离。JSON 用 2,048 个八字节键，读取含释放，
  写出复用同一个 DOM 并逐字节检查输出，单位为每份文档的微秒数。
- 同一程序用 16,384 个动态整数，单独计时共享 Array 首次追加和 Set 克隆、清空、再填、释放。
  另用 8,192 个 64 位键值测预留后的 Map、Set 建表及逐项 Take，输出放在栈上。
  每个阶段的数值为整批微秒数。输出缓冲位于条目地址之间时，仍可能逐项排除重叠。
  smoke 模式各项规模均为正式负载的 1/16。比较这六项新指标时须重新采集相同负载的基线。
- mempool_free 测 65,536 个 1 KiB 对象的置换释放，含单字节校验，不含建池及最终裁剪。
  array_extend 从已预留的空数组开始，连续追加 128 批，每批 64 个动态整数。
  两者均为整批微秒数，分别记录初始页数及批次，smoke 使用 4,096 项和 8 批。
  采集这两项时须使用含相同指标的基准程序。
- heap_transfer 的 handoff 在两个线程间每批移交 256 个 64 B 块，含交接等待。
  两个统计吞吐指标使用八个写线程，固定 64 B 或按线程错位轮换全部 64 档。
  另起线程组测并发写入期间连续 512 次快照的 P99，单位为微秒。尾延迟作为
  observations 逐轮报告，结合吞吐和目标机器调度波动验收。检查每档次数及字节总量。
