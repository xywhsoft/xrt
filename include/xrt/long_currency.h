#ifndef XRT_LONG_CURRENCY_H
#define XRT_LONG_CURRENCY_H

#include <xrt/currency.h>
#include <xrt/int128.h>

#if defined(XRT_FEATURE_LONG_CURRENCY) && \
	(!defined(XRT_FEATURE_CURRENCY) || !defined(XRT_FEATURE_INT128))
	#error "XRT_FEATURE_LONG_CURRENCY requires XRT_FEATURE_CURRENCY and XRT_FEATURE_INT128"
#endif

#define XRT_LONG_CURRENCY_TEXT_CAPACITY 42u

#if defined(XRT_FEATURE_LONG_CURRENCY)
XRT_EXTERN_C_BEGIN

XRT_API bool xrtLongCurrencyParse(xstrview Text, xlongcurrency* pValue);
XRT_API bool xrtLongCurrencyWrite(const xlongcurrency* pValue,
	char* sOutput, size_t iCapacity, size_t* pOutputSize);
XRT_API str xrtLongCurrencyString(const xlongcurrency* pValue);

/* 64 位和 128 位金额互转时，原始整数单位相同。 */
XRT_API xint128status xrtLongCurrencyFromCurrency(xcurrency Value, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencyToCurrency(const xlongcurrency* pValue, xcurrency* pResult);
/* 完整金额单位与四位定点之间转换。 */
XRT_API xint128status xrtLongCurrencyFromInt(const xint128* pWhole, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencyToInt(const xlongcurrency* pValue,
	xcurrencyround Mode, xint128* pWhole);

/* 比较的两个输入均须非空。 */
XRT_API int32 xrtLongCurrencyCompare(const xlongcurrency* pLeft, const xlongcurrency* pRight);
XRT_API xint128status xrtLongCurrencyAdd(const xlongcurrency* pLeft,
	const xlongcurrency* pRight, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencySub(const xlongcurrency* pLeft,
	const xlongcurrency* pRight, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencyNeg(const xlongcurrency* pValue, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencyAbs(const xlongcurrency* pValue, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencyMulInt(const xlongcurrency* pValue,
	int64 iFactor, xlongcurrency* pResult);
/* 保留完整乘积，除法后舍入一次，失败时保留结果。 */
XRT_API xint128status xrtLongCurrencyMulRatio(const xlongcurrency* pValue, int64 iNumerator,
	int64 iDenominator, xcurrencyround Mode, xlongcurrency* pResult);
XRT_API xint128status xrtLongCurrencyRound(const xlongcurrency* pValue, uint32 iDigits,
	xcurrencyround Mode, xlongcurrency* pResult);

XRT_EXTERN_C_END
#endif
#endif
