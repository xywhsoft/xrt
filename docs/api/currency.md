# 货币金额

`xcurrency` 是 `int64` 的别名。每单位金额对应 10000 个原始单位。值域为
`-922337203685477.5808` 到 `922337203685477.5807`。原始值 31415 表示 3.1415。
币种由调用方保存。

## 裁剪与依赖

使用 `<xrt/currency.h>`。单头和模块化构建均可选择 `XRT_MODULE_CURRENCY`，
由模块清单带入整数文本模块。只用 `XRT_MODULE_VALUE` 也可装箱和读取原始金额。

## 稳定契约

任意线程均可调用，各线程使用各自的输出缓冲区。金额以值传递，字符串视图和输出
缓冲区由调用方持有。`xrtCurrencyString` 返回拥有的文本，用 `xrtFree` 释放。
成功的解析、算术和缓冲区写入无需堆分配。零金额统一写成 `0.0000`。

失败后使用 `xrtGetError` 获取错误。解析文本格式非法为 `xrt.number` 域
`XNUMBER_ERROR_FORMAT`，解析超出值域为 `XNUMBER_ERROR_RANGE`。

## 常量

| 常量 | 值 | 语义 |
|---|---|---|
| `XRT_CURRENCY_SCALE` | `INT64_C(10000)` | 每单位金额对应的原始整数单位数。 |
| `XRT_CURRENCY_TEXT_CAPACITY` | `22u` | 可容纳任一金额及其末尾零字节。 |

## 类型

### `xcurrencyround`

指定按绝对值计算余数后如何舍入，舍入后恢复符号。

```c
typedef enum xcurrencyround {
	XCURRENCY_ROUND_TOWARD_ZERO = 0,
	XCURRENCY_ROUND_HALF_EVEN,
	XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO
} xcurrencyround;
```

| 值 | 语义 |
|---|---|
| `XCURRENCY_ROUND_TOWARD_ZERO` | 向零舍入。 |
| `XCURRENCY_ROUND_HALF_EVEN` | 到最近值，中点取偶。 |
| `XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO` | 到最近值，中点远离零。 |

`-0.0005` 舍入到三位小数时，取偶得到 `0.0000`，中点远离零得到 `-0.0010`。

## 文本

解析拒绝多余小数、空白、指数、分组逗号和内嵌零字节。

### `xrtCurrencyParse`

解析完整的 ASCII 十进制金额。允许前导正负号及一至四位小数，也可省略小数点与小数位。

```c
bool xrtCurrencyParse(xstrview Text, xcurrency* pValue);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Text` | 输入 | 有效视图 | 待解析文本。 |
| `pValue` | 输出 | 非空 | 存入精确的原始金额，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_PROTOCOL` — 金额文本格式非法。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyParse(XRT_STR_LITERAL("3.1415"), &Unit) ||
```

### `xrtCurrencyWrite`

固定写出四位小数和末尾零字节。以 NULL 缓冲区和零容量查询文本长度。

```c
bool xrtCurrencyWrite(xcurrency Value,
	char* sOutput, size_t iCapacity, size_t* pOutputSize);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `sOutput` | 输出 | 可空 | 接收文本和末尾零字节。 |
| `iCapacity` | 输入 | NULL 缓冲区时为零 | 缓冲区总容量，单位为字节。 |
| `pOutputSize` | 输出 | 非空且与缓冲区不重叠 | 接收文本长度，长度不含末尾零字节。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 写入文本或完成长度查询。 | — |
| `false` | 写入失败。 | 容量不足时更新所需长度并保留缓冲区。使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 缓冲区容量不足。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyWrite(Rounded, Text, sizeof(Text), &iSize) ) {
```

### `xrtCurrencyString`

分配一份带末尾零字节的四位小数文本。

```c
str xrtCurrencyString(xcurrency Value);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| 非空 | 拥有的金额文本，使用 `xrtFree` 释放。 | — |
| `NULL` | 分配失败。 | 使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_MEMORY` — 文本分配失败。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
str sReceipt = xrtCurrencyString(Rounded);
```

## 转换与算术

### `xrtCurrencyFromInt`

把完整金额单位乘以 `XRT_CURRENCY_SCALE`。

```c
bool xrtCurrencyFromInt(int64 iWhole, xcurrency* pValue);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `iWhole` | 输入 | — | 完整金额单位。 |
| `pValue` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyFromInt(iWhole, &Reference) ||
```

### `xrtCurrencyToInt`

直接舍入为整数金额单位。

```c
bool xrtCurrencyToInt(xcurrency Value,
	xcurrencyround Mode, int64* pWhole);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `Mode` | 输入 | 见 `xcurrencyround` | 选择舍入方式。 |
| `pWhole` | 输出 | 非空 | 存入完整金额单位，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyToInt(Rounded, Round, &iWhole) ||
```

### `xrtCurrencyCompare`

比较两个金额。

```c
int32 xrtCurrencyCompare(xcurrency Left, xcurrency Right);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Left` | 输入 | — | 左侧金额。 |
| `Right` | 输入 | — | 右侧金额。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `-1` | 左侧金额较小。 | — |
| `0` | 金额相等。 | — |
| `1` | 左侧金额较大。 | — |

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
(xrtCurrencyCompare(Rounded, Reference) != -1) ||
```

### `xrtCurrencyAdd`

精确计算两个金额之和。

```c
bool xrtCurrencyAdd(xcurrency Left, xcurrency Right, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Left` | 输入 | — | 左侧加数。 |
| `Right` | 输入 | — | 右侧加数。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyAdd(Subtotal, Fee, &Total) ||
```

### `xrtCurrencySub`

精确计算左侧金额减去右侧金额。

```c
bool xrtCurrencySub(xcurrency Left, xcurrency Right, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Left` | 输入 | — | 被减金额。 |
| `Right` | 输入 | — | 减去的金额。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencySub(Total, Subtotal, &Fee) ||
```

### `xrtCurrencyNeg`

返回金额的相反数。

```c
bool xrtCurrencyNeg(xcurrency Value, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 输入为 `INT64_MIN`。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyNeg(Total, &Refund) ||
```

### `xrtCurrencyAbs`

返回金额的绝对值。

```c
bool xrtCurrencyAbs(xcurrency Value, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 输入为 `INT64_MIN`。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyAbs(Refund, &RefundSize) ||
```

### `xrtCurrencyMulInt`

把金额精确乘以有符号整数。

```c
bool xrtCurrencyMulInt(xcurrency Value, int64 iFactor, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `iFactor` | 输入 | — | 整数乘数。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyMulInt(Unit, 3, &Subtotal) ||
```

### `xrtCurrencyMulRatio`

把金额乘以给定比例。先精确计算宽整数中间结果，再对商舍入并检查范围。

```c
bool xrtCurrencyMulRatio(xcurrency Value, int64 iNumerator,
	int64 iDenominator, xcurrencyround Mode, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `iNumerator` | 输入 | — | 有符号分子。 |
| `iDenominator` | 输入 | 非零 | 有符号分母。 |
| `Mode` | 输入 | 见 `xcurrencyround` | 选择舍入方式。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_VALUE` — 分母为零。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyMulRatio(Subtotal, 5, 100, Round, &Fee) ||
```

### `xrtCurrencyRound`

按指定小数位舍入，返回值仍使用四位定点存储。

```c
bool xrtCurrencyRound(xcurrency Value, uint32 iDigits,
	xcurrencyround Mode, xcurrency* pResult);
```

#### 参数

| 参数 | 方向 | 约束 | 说明 |
|---|---|---|---|
| `Value` | 输入 | — | 原始金额。 |
| `iDigits` | 输入 | 0 至 4 | 舍入后保留的小数位数。 |
| `Mode` | 输入 | 见 `xcurrencyround` | 选择舍入方式。 |
| `pResult` | 输出 | 非空 | 存入计算结果，失败时保留原值。 |

#### 返回值

| 返回 | 含义 | 失败时状态 |
|---|---|---|
| `true` | 计算或转换成功。 | — |
| `false` | 操作失败。 | 保留结果参数，使用 `xrtGetError` 读取错误。 |

#### 错误

- `XERR_ARGUMENT` — 参数非法。
- `XERR_RANGE` — 结果超出金额值域。

#### 范例

[金额结算](../../examples/number/currency/main.c)

```c
!xrtCurrencyRound(Total, 2, Round, &Rounded) ||
```

## 动态值的文本表示

模板的 `{$amount}` 按固定四位小数显示金额。XLON 使用
`currency("3.1415")`，读取后仍为 `XVALUE_CURRENCY`。
JSON 交换可以由双方约定金额字段使用字符串。发送方显式格式化该字段，
接收方使用 `xrtCurrencyParse` 恢复金额。
