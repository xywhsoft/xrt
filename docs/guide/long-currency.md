# 128 位货币金额

选择 `XRT_MODULE_LONG_CURRENCY` 和 `<xrt/long_currency.h>`。`xlongcurrency.Raw`
是一个有符号 128 位整数，每单位金额对应 10000 个原始单位。值域是
`-17014118346046923173168730371588410.5728` 到
`17014118346046923173168730371588410.5727`。

| 操作 | 接口 |
| --- | --- |
| 文本 | `xrtLongCurrencyParse/Write/String`，沿用四位货币的格式和缓冲区契约 |
| 位宽转换 | `xrtLongCurrencyFromCurrency/ToCurrency`，保留原始单位，缩窄检查范围 |
| 整数金额转换 | `xrtLongCurrencyFromInt/ToInt`，使用 `xint128` 完整金额单位，转出时指定舍入 |
| 比较 | `xrtLongCurrencyCompare`，两个输入非空，返回 -1、0 或 1 |
| 受检算术 | `xrtLongCurrencyAdd/Sub/Neg/Abs/MulInt` |
| 比例与舍入 | `xrtLongCurrencyMulRatio/Round`，复用 `xcurrencyround` |

算术返回 `xint128status`，失败保留输出。比例计算保留完整的 192 位乘积，
除以有符号 64 位分母，再按指定方式舍入一次，最后检查金额值域。

[可运行范例](../../examples/number/long_currency/main.c) 演示超出 64 位金额范围的结算。

`xrtValueLongCurrency` 保存长金额标量。XLON 使用 `longcurrency("3.1415")`，
模板的 `{$path}` 固定显示四位小数。
