# 货币金额

`xcurrency` 是 `int64` 的别名。每单位金额对应 `XRT_CURRENCY_SCALE` 个原始单位，
即 10000。值域为 `-922337203685477.5808` 到 `922337203685477.5807`。
原始值 31415 表示金额 3.1415。币种由调用方保存。

使用 `<xrt/currency.h>`；单头和模块化构建都可选择 `XRT_MODULE_CURRENCY`。
只用 `XRT_MODULE_VALUE` 也可通过 `xrtValueCurrency` 装箱和
`xrtValueGetCurrency` 读取原始值。

## 文本

| 函数 | 行为 |
| --- | --- |
| `xrtCurrencyParse(Text, &Value)` | 严格解析完整 ASCII 十进制金额，允许前导符号及一至四位小数，也可省略小数点和小数位。 |
| `xrtCurrencyWrite(Value, Buffer, Capacity, &Size)` | 写出含末尾零字节的四位小数文本。以 NULL 缓冲区和零容量查询长度，长度不含末尾零字节。 |
| `xrtCurrencyString(Value)` | 返回拥有的四位小数文本，使用 `xrtFree` 释放。 |

解析拒绝多余小数、空白、指数、分组逗号和内嵌零字节。零金额统一写成 `0.0000`。
`XRT_CURRENCY_TEXT_CAPACITY` 可容纳任一金额及其末尾零字节。
写缓冲区过小时返回 `XERR_RANGE`，更新所需长度，保留缓冲区内容。

```c
xcurrency Amount;
char Text[XRT_CURRENCY_TEXT_CAPACITY];
size_t Size;
bool Ok = xrtCurrencyParse(XRT_STR_LITERAL("3.14"), &Amount) &&
	xrtCurrencyWrite(Amount, Text, sizeof(Text), &Size);
/* Ok 为 true 时 Amount 为 31400，Text 为 "3.1400"。 */
```

## 转换与算术

| 函数 | 行为 |
| --- | --- |
| `xrtCurrencyFromInt` / `xrtCurrencyToInt` | 在完整金额单位与原始单位之间转换。转入会检查范围，转出按指定模式舍入。 |
| `xrtCurrencyCompare` | 按大小关系返回 -1、0 或 1。 |
| `xrtCurrencyAdd` / `xrtCurrencySub` | 精确加减，检查范围。 |
| `xrtCurrencyNeg` / `xrtCurrencyAbs` | 取负值或绝对值，检查范围。 |
| `xrtCurrencyMulInt` | 按有符号整数数量放大或缩小金额，检查范围。 |
| `xrtCurrencyMulRatio` | 对原始金额乘以有符号整数分子，再除以有符号整数分母。宽整数中间结果保留精度，只在最后舍入并检查范围。 |
| `xrtCurrencyRound` | 按指定模式舍入到零至四位小数，结果继续使用四位定点存储。 |

`XCURRENCY_ROUND_TOWARD_ZERO` 截断余数。
`XCURRENCY_ROUND_HALF_EVEN` 舍入到最近值，中点取偶。
`XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO` 舍入到最近值，中点远离零。
`-0.0005` 舍入到三位小数时，取偶得到 `0.0000`，中点远离零得到 `-0.0010`。

解析和算术失败时保持金额结果参数不变。格式错误为 `XERR_PROTOCOL`，超出值域为
`XERR_RANGE`，零分母为 `XERR_VALUE`，无效参数为 `XERR_ARGUMENT`。
成功的解析、算术和缓冲区写入无需堆分配。
