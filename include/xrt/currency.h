#ifndef XRT_CURRENCY_H
#define XRT_CURRENCY_H

#include <xrt/core.h>



#if defined(XRT_FEATURE_CURRENCY) && !defined(XRT_FEATURE_NUMBER_INTEGER)
	#error "XRT_FEATURE_CURRENCY requires XRT_FEATURE_NUMBER_INTEGER"
#endif



#define XRT_CURRENCY_SCALE INT64_C(10000)
#define XRT_CURRENCY_TEXT_CAPACITY 22u



#if defined(XRT_FEATURE_CURRENCY)

typedef enum xcurrencyround {
	XCURRENCY_ROUND_TOWARD_ZERO = 0,
	XCURRENCY_ROUND_HALF_EVEN,
	XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO
} xcurrencyround;



XRT_EXTERN_C_BEGIN

/* 严格解析有可选符号的十进制金额，允许最多四位小数。 */
XRT_API bool xrtCurrencyParse(xstrview Text, xcurrency* pValue);

/*
	固定写出四位小数。NULL 缓冲区与零容量组合只查询文本长度。
	文本长度不含末尾零字节。容量不足时只返回所需长度，不改缓冲区。
*/
XRT_API bool xrtCurrencyWrite(xcurrency Value,
	char* sOutput, size_t iCapacity, size_t* pOutputSize);

/* 返回由 xrtFree 释放的末尾补零文本。 */
XRT_API str xrtCurrencyString(xcurrency Value);

/* 按完整金额单位转换整数。 */
XRT_API bool xrtCurrencyFromInt(int64 iWhole, xcurrency* pValue);
XRT_API bool xrtCurrencyToInt(xcurrency Value,
	xcurrencyround Mode, int64* pWhole);

/* 返回 -1、0 或 1。 */
XRT_API int32 xrtCurrencyCompare(xcurrency Left, xcurrency Right);

/* 算术失败时保持结果参数不变。 */
XRT_API bool xrtCurrencyAdd(xcurrency Left, xcurrency Right, xcurrency* pResult);
XRT_API bool xrtCurrencySub(xcurrency Left, xcurrency Right, xcurrency* pResult);
XRT_API bool xrtCurrencyNeg(xcurrency Value, xcurrency* pResult);
XRT_API bool xrtCurrencyAbs(xcurrency Value, xcurrency* pResult);
XRT_API bool xrtCurrencyMulInt(xcurrency Value, int64 iFactor, xcurrency* pResult);

/* 计算 Value * Numerator / Denominator，并对最终金额只舍入一次。 */
XRT_API bool xrtCurrencyMulRatio(xcurrency Value, int64 iNumerator,
	int64 iDenominator, xcurrencyround Mode, xcurrency* pResult);

/* 舍入到零至四位小数，结果仍以四位定点表示。 */
XRT_API bool xrtCurrencyRound(xcurrency Value, uint32 iDigits,
	xcurrencyround Mode, xcurrency* pResult);

XRT_EXTERN_C_END

#endif

#endif
