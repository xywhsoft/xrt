# 128 位整数

选择 `XRT_MODULE_INT128` 和 `<xrt/int128.h>`。`xint128` 使用有符号补码，
`xuint128` 使用无符号解释。两个类型都由低、高两个 `uint64` 组成。此布局适用于
C 接口。跨系统交换数据时使用带明确字节序的编码或下面的文本接口。

| 操作 | 接口 |
| --- | --- |
| 比较 | `xrtInt128Compare`、`xrtUInt128Compare`，输入非空，返回 -1、0 或 1 |
| 受检算术 | `xrtInt128Add/Sub/Mul/Neg`、`xrtUInt128Add/Sub/Mul` |
| 商余 | `xrtInt128DivRem`、`xrtUInt128DivRem`，至少提供一个输出且两个输出不重叠 |
| 移位 | `xrtInt128ShiftLeft/ShiftRight`、`xrtUInt128ShiftLeft/ShiftRight`，计数为 0 至 127 |
| 位运算 | `xrtInt128And/Or/Xor/Not`、`xrtUInt128And/Or/Xor/Not` |
| 转换 | `xrtInt128FromInt64/ToInt64/FromUInt128`、`xrtUInt128FromUInt64/ToUInt64/FromInt128` |
| 文本 | `xrtInt128Parse/Write/String`、`xrtUInt128Parse/Write/String` |

受检操作返回 `xint128status`，失败保留输出。整数除法向零截断，余数跟随被除数的
符号。有符号最小值除以 -1 报溢出。有符号左移要求非负且结果可表示，右移保留符号。
整数文本沿用 `number.h` 的基数、符号、可选前缀和分隔符规则。
缓冲区容量不足时更新所需长度，文本缓冲区保持原样。

XRT 优先使用编译器的宽整数能力。可用 `XRT_INT128_FORCE_PORTABLE` 验证双字实现。
只有验证目标编译与链接后才启用替代的 `XRT_INT128_USE_BITINT`，或在 clang-cl 上
显式指定 `XRT_INT128_NATIVE_DIVISION`。如果最终链接器不提供产生目标文件的编译器运行库，
可以指定 `XRT_INT128_FORCE_PORTABLE_DIVISION`，仅切换除法和取余后端。公开结果和类型布局遵循同一契约。

[可运行范例](../../examples/number/int128/main.c) 将 2^64 乘以 3。

`xrtValueInt128` 和 `xrtValueUInt128` 保存独立的动态类型。XLON 使用
`int128("42")` 和 `uint128("42")` 保留具体类型。模板的 `{$path}` 输出
完整十进制文本。JSON 交换可由双方显式约定字符串字段来保留所有数字。
