# Map 性能基准

`bench_map.c` 迁移旧版 `Dict` 的百万插入、千万命中查询资产，用于发布前比较
Map 热路径、哈希实现、桶扩容和堆分配器变更。基准默认预留容量，使插入结果主要反映
条目分配、键复制与哈希成本；查询仍包含旧版基线使用的十进制键构造成本。

## Windows GCC

```powershell
E:\software\w64devkit\bin\gcc.exe -O3 -std=c11 -Wall -Wextra -Werror `
	-I include dev\bench\map\bench_map.c -o out\bench_map.exe
out\bench_map.exe 1000000 10000000
```

## TinyCC

```powershell
E:\software\tcc\tcc.exe -O2 -Wall -m32 -I include `
	dev\bench\map\bench_map.c -o out\bench_map_tcc.exe
out\bench_map_tcc.exe 1000000 10000000
```

参数依次为插入数量和查询数量。程序会验证键数、每次查询的值与最终校验和；
任何功能错误返回非零。不同机器的绝对速率不能直接作为统一阈值，同一发布环境应保留
编译器、架构、参数和结果，再与上一个稳定版本比较。

当前基线见 `MAP_BENCH_20260728.md`。

## 纯查询基准

`bench_map_lookup.c` 使用 256 个四字节整数键。默认和自定义策略使用相同的哈希与字节比较。
第三组让 16 个键的哈希全部为 0，命中会遍历不同长度的桶链，未命中会遍历整个桶链。
各组分别输出命中与未命中的平均纳秒数，包含逐项结果核对。计时不包含插入、文本格式化和释放。

```sh
gcc -O2 -std=c11 -Wall -Wextra -Werror dev/bench/map/bench_map_lookup.c -o bench_map_lookup -pthread -lm
./bench_map_lookup 1500000
```

Windows GCC 可去掉 `-pthread -lm`。参数为每组单项查询次数，碰撞组使用四分之一（向上取整）。
可用 `XBENCH_PIN_CPU` 指定逻辑处理器。对比两个版本时使用同一编译器和参数，先预热再交替执行多轮，比较中位数。
