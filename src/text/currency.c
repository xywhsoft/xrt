#include "../internal/xrt_number.h"

#include <xrt/currency.h>



#if defined(XRT_FEATURE_CURRENCY)

static const uint32 __xrtCurrencyPowers[] = { 1u, 10u, 100u, 1000u, 10000u };



static uint64 __xrtCurrencyMagnitude(int64 iValue)
{
	return iValue < 0 ? UINT64_C(0) - (uint64)iValue : (uint64)iValue;
}



static uint64 __xrtCurrencyLimit(bool bNegative)
{
	return (uint64)INT64_MAX + (uint64)bNegative;
}



/* 幅值已按对应符号检查。 */
static int64 __xrtCurrencySigned(uint64 iMagnitude, bool bNegative)
{
	if ( bNegative && (iMagnitude == __xrtCurrencyLimit(true)) ) {
		return INT64_MIN;
	}
	return bNegative ? -(int64)iMagnitude : (int64)iMagnitude;
}



XRT_API bool xrtCurrencyParse(xstrview Text, xcurrency* pValue)
{
	uint64 iMagnitude = 0;
	uint32 iDecimals = 0;
	size_t i = 0;
	bool bNegative = false;
	bool bFraction = false;

	if ( (pValue == NULL) || ((Text.Data == NULL) && (Text.Size != 0)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( (Text.Size != 0) && ((Text.Data[0] == '-') || (Text.Data[0] == '+')) ) {
		bNegative = Text.Data[0] == '-';
		++i;
	}
	if ( (i == Text.Size) || (Text.Data[i] < '0') || (Text.Data[i] > '9') ) {
		goto InvalidText;
	}
	uint64 iLimit = __xrtCurrencyLimit(bNegative);
	for ( ; i < Text.Size; ++i ) {
		char ch = Text.Data[i];

		if ( (ch == '.') && !bFraction ) {
			bFraction = true;
			continue;
		}
		if ( (ch < '0') || (ch > '9') || (bFraction && (++iDecimals > 4u)) ) {
			goto InvalidText;
		}
		uint64 iDigit = (uint64)(ch - '0');
		if ( iMagnitude > (iLimit - iDigit) / UINT64_C(10) ) {
			goto OutOfRange;
		}
		iMagnitude = iMagnitude * UINT64_C(10) + iDigit;
	}
	if ( bFraction && (iDecimals == 0) ) {
		goto InvalidText;
	}
	uint64 iScale = __xrtCurrencyPowers[4u - iDecimals];
	if ( iMagnitude > iLimit / iScale ) {
		goto OutOfRange;
	}
	*pValue = __xrtCurrencySigned(iMagnitude * iScale, bNegative);
	return true;

InvalidText:
	__xrtNumberError(XERR_PROTOCOL, XNUMBER_ERROR_FORMAT,
		"currency-parse", "expected a decimal amount with at most four fractional digits");
	return false;

OutOfRange:
	__xrtNumberError(XERR_RANGE, XNUMBER_ERROR_RANGE,
		"currency-parse", "currency amount is out of range");
	return false;
}



static size_t __xrtCurrencyFormat(xcurrency Value, char* sText)
{
	uint64 iMagnitude = __xrtCurrencyMagnitude(Value);
	size_t iSign = (Value < 0) ? 1u : 0u;
	size_t iSize = 0;
	uint32 iFraction = (uint32)(iMagnitude % XRT_CURRENCY_SCALE);

	if ( iSign != 0 ) {
		sText[0] = '-';
	}
	/* The maximum whole part is 15 digits, so this buffer always fits. */
	(void)xrtUIntWrite(iMagnitude / XRT_CURRENCY_SCALE, 10u,
		sText + iSign, XRT_CURRENCY_TEXT_CAPACITY - iSign, &iSize, 0);
	iSize += iSign;
	sText[iSize++] = '.';
	for ( uint32 i = 4; i != 0; --i ) {
		sText[iSize + i - 1u] = (char)('0' + iFraction % 10u);
		iFraction /= 10u;
	}
	return iSize + 4u;
}



XRT_API bool xrtCurrencyWrite(xcurrency Value,
	char* sOutput, size_t iCapacity, size_t* pOutputSize)
{
	char sText[XRT_CURRENCY_TEXT_CAPACITY];

	if ( (pOutputSize == NULL) || ((sOutput == NULL) && (iCapacity != 0)) ||
		 ((sOutput != NULL) && __xrtRangesOverlap(
			 pOutputSize, sizeof(*pOutputSize), sOutput, iCapacity)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	size_t iSize = __xrtCurrencyFormat(Value, sText);
	return __xrtNumberWriteResult(sText, iSize, sOutput, iCapacity, pOutputSize);
}



XRT_API str xrtCurrencyString(xcurrency Value)
{
	char sText[XRT_CURRENCY_TEXT_CAPACITY];
	size_t iSize = __xrtCurrencyFormat(Value, sText);
	str sResult = (str)xrtMalloc(iSize + 1u);

	if ( sResult != NULL ) {
		memcpy(sResult, sText, iSize);
		sResult[iSize] = '\0';
	}
	return sResult;
}



XRT_API int32 xrtCurrencyCompare(xcurrency Left, xcurrency Right)
{
	return (Left > Right) - (Left < Right);
}



XRT_API bool xrtCurrencyAdd(xcurrency Left, xcurrency Right, xcurrency* pResult)
{
	if ( pResult == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( ((Right > 0) && (Left > INT64_MAX - Right)) ||
		 ((Right < 0) && (Left < INT64_MIN - Right)) ) {
		__xrtErrorSetRange();
		return false;
	}
	*pResult = Left + Right;
	return true;
}



XRT_API bool xrtCurrencySub(xcurrency Left, xcurrency Right, xcurrency* pResult)
{
	if ( pResult == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( ((Right > 0) && (Left < INT64_MIN + Right)) ||
		 ((Right < 0) && (Left > INT64_MAX + Right)) ) {
		__xrtErrorSetRange();
		return false;
	}
	*pResult = Left - Right;
	return true;
}



XRT_API bool xrtCurrencyNeg(xcurrency Value, xcurrency* pResult)
{
	return xrtCurrencySub(0, Value, pResult);
}



XRT_API bool xrtCurrencyAbs(xcurrency Value, xcurrency* pResult)
{
	if ( pResult == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( Value < 0 ) {
		return xrtCurrencyNeg(Value, pResult);
	}
	*pResult = Value;
	return true;
}



/* Divide the exact 128-bit product by a nonzero magnitude of an int64. */
static bool __xrtCurrencyDivideProduct(uint64 iLeft, uint64 iRight,
	uint64 iDivisor, uint64* pQuotient, uint64* pRemainder)
{
	uint64 iHigh, iLow;
	#if defined(__SIZEOF_INT128__)
		__uint128_t iProduct = (__uint128_t)iLeft * iRight;

		iHigh = (uint64)(iProduct >> 64u);
		iLow = (uint64)iProduct;
	#else
		uint64 iLeftLow = (uint32)iLeft, iLeftHigh = iLeft >> 32u;
		uint64 iRightLow = (uint32)iRight, iRightHigh = iRight >> 32u;
		uint64 iLowProduct = iLeftLow * iRightLow;
		uint64 iMiddle = iLeftHigh * iRightLow + (iLowProduct >> 32u);
		uint64 iCross = iLeftLow * iRightHigh + (uint32)iMiddle;

		iHigh = iLeftHigh * iRightHigh + (iMiddle >> 32u) + (iCross >> 32u);
		iLow = (iCross << 32u) | (uint32)iLowProduct;
	#endif
	if ( iHigh >= iDivisor ) {
		return false;
	}
	if ( iHigh == 0 ) {
		*pQuotient = iLow / iDivisor;
		*pRemainder = iLow % iDivisor;
		return true;
	}
	#if defined(__SIZEOF_INT128__) && defined(__x86_64__) && !defined(__TINYC__)
		/* The range check above guarantees that the hardware quotient fits.
		 * Keep this path independent of the producer's 128-bit division runtime. */
		__asm__("divq %4" : "=a"(*pQuotient), "=d"(*pRemainder)
			: "0"(iLow), "1"(iHigh), "r"(iDivisor) : "cc");
	#elif defined(__SIZEOF_INT128__)
		*pQuotient = (uint64)(iProduct / iDivisor);
		*pRemainder = (uint64)(iProduct % iDivisor);
	#else
		uint64 iQuotient = 0;
		uint64 iRemainder = iHigh;

		for ( uint32 iBits = 64; iBits != 0; --iBits ) {
			/* iRemainder < iDivisor <= 2^63, so shifting fits. */
			iRemainder = (iRemainder << 1u) | ((iLow >> (iBits - 1u)) & 1u);
			iQuotient <<= 1u;
			if ( iRemainder >= iDivisor ) {
				iRemainder -= iDivisor;
				iQuotient |= 1u;
			}
		}
		*pQuotient = iQuotient;
		*pRemainder = iRemainder;
	#endif
	return true;
}



XRT_API bool xrtCurrencyMulRatio(xcurrency Value, int64 iNumerator,
	int64 iDenominator, xcurrencyround Mode, xcurrency* pResult)
{
	uint64 iQuotient, iRemainder;
	uint64 iDivisor = __xrtCurrencyMagnitude(iDenominator);
	bool bNegative = ((Value < 0) != (iNumerator < 0)) != (iDenominator < 0);

	if ( (pResult == NULL) || ((uint32)Mode > XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( iDivisor == 0 ) {
		__xrtErrorSetValue();
		return false;
	}
	if ( !__xrtCurrencyDivideProduct(__xrtCurrencyMagnitude(Value),
		__xrtCurrencyMagnitude(iNumerator), iDivisor, &iQuotient, &iRemainder) ) {
		__xrtErrorSetRange();
		return false;
	}
	uint64 iOtherHalf = iDivisor - iRemainder;
	bool bIncrement = (Mode != XCURRENCY_ROUND_TOWARD_ZERO) &&
		((iRemainder > iOtherHalf) || ((iRemainder == iOtherHalf) &&
		 ((Mode == XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO) || ((iQuotient & 1u) != 0))));
	if ( iQuotient > __xrtCurrencyLimit(bNegative) - (uint64)bIncrement ) {
		__xrtErrorSetRange();
		return false;
	}
	*pResult = __xrtCurrencySigned(iQuotient + (uint64)bIncrement, bNegative);
	return true;
}



XRT_API bool xrtCurrencyMulInt(xcurrency Value, int64 iFactor, xcurrency* pResult)
{
	return xrtCurrencyMulRatio(Value, iFactor, 1, XCURRENCY_ROUND_TOWARD_ZERO, pResult);
}



XRT_API bool xrtCurrencyFromInt(int64 iWhole, xcurrency* pValue)
{
	return xrtCurrencyMulInt(iWhole, XRT_CURRENCY_SCALE, pValue);
}



XRT_API bool xrtCurrencyToInt(xcurrency Value, xcurrencyround Mode, int64* pWhole)
{
	return xrtCurrencyMulRatio(Value, 1, XRT_CURRENCY_SCALE, Mode, pWhole);
}



XRT_API bool xrtCurrencyRound(xcurrency Value, uint32 iDigits,
	xcurrencyround Mode, xcurrency* pResult)
{
	xcurrency Rounded;

	if ( (iDigits > 4u) || (pResult == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	int64 iStep = __xrtCurrencyPowers[4u - iDigits];
	return xrtCurrencyMulRatio(Value, 1, iStep, Mode, &Rounded) &&
		xrtCurrencyMulInt(Rounded, iStep, pResult);
}

#endif
