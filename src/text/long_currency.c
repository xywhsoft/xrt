#include "../internal/xrt_int128.h"
#include <xrt/long_currency.h>

#if defined(XRT_FEATURE_LONG_CURRENCY)

static const uint32 __xrtLongCurrencyPowers[] = { 1u, 10u, 100u, 1000u, 10000u };

XRT_API bool xrtLongCurrencyParse(xstrview Text, xlongcurrency* pValue)
{
	size_t i = 0;
	uint32 iDecimals = 0;
	bool bNegative = false, bFraction = false;
	xuint128 Magnitude = { 0, 0 };

	if ( !pValue || (!Text.Data && Text.Size) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( Text.Size && ((Text.Data[0] == '-') || (Text.Data[0] == '+')) ) {
		bNegative = Text.Data[0] == '-';
		++i;
	}
	if ( (i == Text.Size) || (Text.Data[i] < '0') || (Text.Data[i] > '9') ) goto Invalid;
	xuint128 Limit = __xrtWideSignedLimit(bNegative);
	for ( ; i < Text.Size; ++i ) {
		char ch = Text.Data[i];
		if ( (ch == '.') && !bFraction ) {
			bFraction = true;
			continue;
		}
		if ( (ch < '0') || (ch > '9') || (bFraction && (++iDecimals > 4u)) ) goto Invalid;
		if ( !__xrtWideAppendDigit(&Magnitude, 10u, (uint32)(ch - '0'), Limit) ) goto Overflow;
	}
	if ( bFraction && (iDecimals == 0) ) goto Invalid;
	if ( !__xrtWideAppendDigit(&Magnitude, __xrtLongCurrencyPowers[4u - iDecimals],
		0, Limit) ) goto Overflow;
	pValue->Raw = __xrtWideSigned(bNegative ? __xrtWideNeg(Magnitude) : Magnitude);
	return true;

Invalid:
	__xrtNumberError(XERR_PROTOCOL, XNUMBER_ERROR_FORMAT, "long-currency-parse",
		"expected a decimal amount with at most four fractional digits");
	return false;
Overflow:
	__xrtNumberError(XERR_RANGE, XNUMBER_ERROR_RANGE, "long-currency-parse",
		"currency amount is out of range");
	return false;
}

static size_t __xrtLongCurrencyFormat(const xlongcurrency* pValue, char* sOutput)
{
	char Raw[39];
	char* sEnd = Raw + sizeof(Raw);
	xuint128 Bits = __xrtWideBits(pValue->Raw);
	char* sDigits = __xrtWideDigits(__xrtWideMagnitude(Bits), 10, false, sEnd);
	size_t iDigits = (size_t)(sEnd - sDigits);
	size_t iSign = __xrtWideNegative(Bits) ? 1u : 0u;
	char* sText = sOutput + iSign;
	if ( iSign ) sOutput[0] = '-';
	if ( iDigits <= 4u ) {
		memcpy(sText, "0.0000", 6u);
		memcpy(sText + 6u - iDigits, sDigits, iDigits);
		return iSign + 6u;
	}
	size_t iWhole = iDigits - 4u;
	memcpy(sText, sDigits, iWhole);
	sText[iWhole] = '.';
	memcpy(sText + iWhole + 1u, sDigits + iWhole, 4u);
	return iSign + iDigits + 1u;
}

XRT_API bool xrtLongCurrencyWrite(const xlongcurrency* pValue,
	char* sOutput, size_t iCapacity, size_t* pOutputSize)
{
	char Buffer[XRT_LONG_CURRENCY_TEXT_CAPACITY];
	if ( !pValue || !pOutputSize || (!sOutput && iCapacity) ||
		 (sOutput && __xrtRangesOverlap(pOutputSize, sizeof(*pOutputSize), sOutput, iCapacity)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	size_t iSize = __xrtLongCurrencyFormat(pValue, Buffer);
	return __xrtNumberWriteResult(Buffer, iSize, sOutput, iCapacity, pOutputSize);
}

XRT_API str xrtLongCurrencyString(const xlongcurrency* pValue)
{
	char Buffer[XRT_LONG_CURRENCY_TEXT_CAPACITY];
	size_t iSize;
	if ( !xrtLongCurrencyWrite(pValue, Buffer, sizeof(Buffer), &iSize) ) return NULL;
	str sText = (str)xrtMalloc(iSize + 1u);
	if ( sText ) memcpy(sText, Buffer, iSize + 1u);
	return sText;
}

XRT_API xint128status xrtLongCurrencyFromCurrency(xcurrency Value, xlongcurrency* pResult)
{
	return xrtInt128FromInt64(Value, pResult ? &pResult->Raw : NULL);
}

XRT_API xint128status xrtLongCurrencyToCurrency(const xlongcurrency* pValue, xcurrency* pResult)
{
	return xrtInt128ToInt64(pValue ? &pValue->Raw : NULL, pResult);
}

XRT_API int32 xrtLongCurrencyCompare(const xlongcurrency* pLeft, const xlongcurrency* pRight)
{
	return xrtInt128Compare(&pLeft->Raw, &pRight->Raw);
}

XRT_API xint128status xrtLongCurrencyAdd(const xlongcurrency* pLeft,
	const xlongcurrency* pRight, xlongcurrency* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	return xrtInt128Add(&pLeft->Raw, &pRight->Raw, &pResult->Raw);
}

XRT_API xint128status xrtLongCurrencySub(const xlongcurrency* pLeft,
	const xlongcurrency* pRight, xlongcurrency* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	return xrtInt128Sub(&pLeft->Raw, &pRight->Raw, &pResult->Raw);
}

XRT_API xint128status xrtLongCurrencyNeg(const xlongcurrency* pValue, xlongcurrency* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	return xrtInt128Neg(&pValue->Raw, &pResult->Raw);
}

XRT_API xint128status xrtLongCurrencyAbs(const xlongcurrency* pValue, xlongcurrency* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( __xrtWideNegative(__xrtWideBits(pValue->Raw)) ) return xrtLongCurrencyNeg(pValue, pResult);
	*pResult = *pValue;
	return XINT128_OK;
}

static uint64 __xrtLongCurrencyMagnitude64(int64 iValue)
{
	return iValue < 0 ? UINT64_C(0) - (uint64)iValue : (uint64)iValue;
}

static xint128status __xrtLongCurrencyRatio(const xint128* pValue, int64 iNumerator,
	int64 iDenominator, xcurrencyround Mode, xint128* pResult)
{
	if ( !pValue || !pResult || ((uint32)Mode > XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO) ) {
		return XINT128_INVALID_ARGUMENT;
	}
	if ( iDenominator == 0 ) return XINT128_DIVISION_BY_ZERO;
	xuint128 Bits = __xrtWideBits(*pValue), Product, Quotient;
	uint64 iDivisor = __xrtLongCurrencyMagnitude64(iDenominator);
	uint64 iTop = __xrtWideMulWord(__xrtWideMagnitude(Bits),
		__xrtLongCurrencyMagnitude64(iNumerator), &Product);
	if ( iTop >= iDivisor ) return XINT128_OVERFLOW;
	uint64 iRemainder;
	Quotient.High = __xrtWideDivWord(iTop, Product.High, iDivisor, &iRemainder);
	Quotient.Low = __xrtWideDivWord(iRemainder, Product.Low, iDivisor, &iRemainder);
	bool bNegative = (__xrtWideNegative(Bits) != (iNumerator < 0)) != (iDenominator < 0);
	xuint128 Limit = __xrtWideSignedLimit(bNegative);
	uint64 iOtherHalf = iDivisor - iRemainder;
	bool bIncrement = (Mode != XCURRENCY_ROUND_TOWARD_ZERO) &&
		((iRemainder > iOtherHalf) || ((iRemainder == iOtherHalf) &&
		 ((Mode == XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO) || ((Quotient.Low & 1u) != 0))));
	int32 iCompared = __xrtWideCompare(Quotient, Limit);
	if ( (iCompared > 0) || ((iCompared == 0) && bIncrement) ) return XINT128_OVERFLOW;
	if ( bIncrement ) Quotient = __xrtWideAdd(Quotient, (xuint128){ 1, 0 });
	*pResult = __xrtWideSigned(bNegative ? __xrtWideNeg(Quotient) : Quotient);
	return XINT128_OK;
}

XRT_API xint128status xrtLongCurrencyMulRatio(const xlongcurrency* pValue, int64 iNumerator,
	int64 iDenominator, xcurrencyround Mode, xlongcurrency* pResult)
{
	return __xrtLongCurrencyRatio(pValue ? &pValue->Raw : NULL, iNumerator, iDenominator,
		Mode, pResult ? &pResult->Raw : NULL);
}

XRT_API xint128status xrtLongCurrencyMulInt(const xlongcurrency* pValue, int64 iFactor, xlongcurrency* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	xint128 Factor;
	(void)xrtInt128FromInt64(iFactor, &Factor);
	return xrtInt128Mul(&pValue->Raw, &Factor, &pResult->Raw);
}

XRT_API xint128status xrtLongCurrencyFromInt(const xint128* pWhole, xlongcurrency* pResult)
{
	const xint128 Scale = { XRT_CURRENCY_SCALE, 0 };
	return xrtInt128Mul(pWhole, &Scale, pResult ? &pResult->Raw : NULL);
}

XRT_API xint128status xrtLongCurrencyToInt(const xlongcurrency* pValue,
	xcurrencyround Mode, xint128* pWhole)
{
	return __xrtLongCurrencyRatio(pValue ? &pValue->Raw : NULL, 1,
		XRT_CURRENCY_SCALE, Mode, pWhole);
}

XRT_API xint128status xrtLongCurrencyRound(const xlongcurrency* pValue, uint32 iDigits,
	xcurrencyround Mode, xlongcurrency* pResult)
{
	if ( !pValue || !pResult || (iDigits > 4u) ) return XINT128_INVALID_ARGUMENT;
	if ( iDigits == 4u ) {
		if ( (uint32)Mode > XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO ) return XINT128_INVALID_ARGUMENT;
		*pResult = *pValue;
		return XINT128_OK;
	}
	int64 iStep = __xrtLongCurrencyPowers[4u - iDigits];
	xlongcurrency Rounded;
	xint128status Status = xrtLongCurrencyMulRatio(pValue, 1, iStep, Mode, &Rounded);
	return Status == XINT128_OK ? xrtLongCurrencyMulInt(&Rounded, iStep, pResult) : Status;
}

#endif
