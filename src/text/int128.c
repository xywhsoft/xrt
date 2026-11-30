#include "../internal/xrt_int128.h"

#if defined(XRT_FEATURE_INT128)

/* Native division may require support from the final linker's compiler runtime. */
#if defined(XRT_INTERNAL_NATIVE_UINT128) && !defined(XRT_INT128_FORCE_PORTABLE_DIVISION) && \
	(!defined(_MSC_VER) || defined(XRT_INT128_NATIVE_DIVISION))
	#define XRT_INTERNAL_NATIVE_WIDE_DIVISION
#endif

uint64 __xrtWideDivWord(uint64 iHigh, uint64 iLow, uint64 iWord, uint64* pRemainder)
{
	if ( iHigh == 0 ) {
		*pRemainder = iLow % iWord;
		return iLow / iWord;
	}
	if ( iWord <= UINT32_MAX ) {
		uint64 iTop = (iHigh << 32u) | (iLow >> 32u);
		uint64 iBottom = ((iTop % iWord) << 32u) | (uint32)iLow;
		*pRemainder = iBottom % iWord;
		return ((iTop / iWord) << 32u) | (iBottom / iWord);
	}
	#if defined(XRT_INTERNAL_NATIVE_WIDE_DIVISION)
		xrt_native_uint128 Dividend = __xrtWideNative((xuint128){ iLow, iHigh });
		*pRemainder = (uint64)(Dividend % iWord);
		return (uint64)(Dividend / iWord);
	#else
		uint64 iQuotient = 0;
		for ( uint32 iBits = 64u; iBits != 0; --iBits ) {
			bool bCarry = (iHigh & XRT_INT128_SIGN) != 0;
			iHigh = (iHigh << 1u) | ((iLow >> (iBits - 1u)) & 1u);
			iQuotient <<= 1u;
			if ( bCarry || (iHigh >= iWord) ) {
				iHigh -= iWord;
				iQuotient |= 1u;
			}
		}
		*pRemainder = iHigh;
		return iQuotient;
	#endif
}

void __xrtWideDivide(xuint128 Left, xuint128 Right,
	xuint128* pQuotient, xuint128* pRemainder)
{
	if ( Right.High == 0 ) {
		pQuotient->High = Left.High / Right.Low;
		pQuotient->Low = __xrtWideDivWord(Left.High % Right.Low,
			Left.Low, Right.Low, &pRemainder->Low);
		pRemainder->High = 0;
		return;
	}
	#if defined(XRT_INTERNAL_NATIVE_WIDE_DIVISION)
		xrt_native_uint128 Dividend = __xrtWideNative(Left);
		xrt_native_uint128 Divisor = __xrtWideNative(Right);
		*pQuotient = __xrtWideSplit(Dividend / Divisor);
		*pRemainder = __xrtWideSplit(Dividend % Divisor);
	#else
		/* Divisor is at least 2^64; at most 64 quotient bits are needed. */
		uint64 iQuotient = 0;
		for ( uint32 iBits = 64u; iBits != 0; --iBits ) {
			uint32 iShift = iBits - 1u;
			if ( __xrtWideCompare(__xrtWideRight(Left, iShift), Right) >= 0 ) {
				Left = __xrtWideSub(Left, __xrtWideLeft(Right, iShift));
				iQuotient |= UINT64_C(1) << iShift;
			}
		}
		*pQuotient = (xuint128){ iQuotient, 0 };
		*pRemainder = Left;
	#endif
}

bool __xrtWideMultiply(xuint128 Left, xuint128 Right, xuint128* pProduct)
{
	#if defined(XRT_INTERNAL_NATIVE_UINT128) && (defined(__GNUC__) || defined(__clang__))
		xrt_native_uint128 Product;
		if ( __builtin_mul_overflow(__xrtWideNative(Left), __xrtWideNative(Right), &Product) ) {
			return false;
		}
		*pProduct = __xrtWideSplit(Product);
		return true;
	#else
	xuint128 Low, Cross;

	if ( ((Left.High != 0) && (Right.High != 0)) ||
		 (__xrtWideMulWord(Left, Right.Low, &Low) != 0) ) {
		return false;
	}
	Cross = __xrtWideMul64(Left.Low, Right.High);
	if ( (Cross.High != 0) || (UINT64_MAX - Low.High < Cross.Low) ) {
		return false;
	}
	*pProduct = (xuint128){ Low.Low, Low.High + Cross.Low };
	return true;
	#endif
}

XRT_API int32 xrtInt128Compare(const xint128* pLeft, const xint128* pRight)
{
	xuint128 Left = __xrtWideBits(*pLeft), Right = __xrtWideBits(*pRight);
	if ( __xrtWideNegative(Left) != __xrtWideNegative(Right) ) {
		return __xrtWideNegative(Left) ? -1 : 1;
	}
	return __xrtWideCompare(Left, Right);
}

XRT_API int32 xrtUInt128Compare(const xuint128* pLeft, const xuint128* pRight)
{
	return __xrtWideCompare(*pLeft, *pRight);
}

XRT_API xint128status xrtInt128Add(const xint128* pLeft, const xint128* pRight, xint128* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	xuint128 Left = __xrtWideBits(*pLeft), Right = __xrtWideBits(*pRight);
	xuint128 Sum = __xrtWideAdd(Left, Right);
	if ( ((Left.High ^ Sum.High) & (Right.High ^ Sum.High) & XRT_INT128_SIGN) != 0 ) {
		return XINT128_OVERFLOW;
	}
	*pResult = __xrtWideSigned(Sum);
	return XINT128_OK;
}

XRT_API xint128status xrtInt128Sub(const xint128* pLeft, const xint128* pRight, xint128* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	xuint128 Left = __xrtWideBits(*pLeft), Right = __xrtWideBits(*pRight);
	xuint128 Difference = __xrtWideSub(Left, Right);
	if ( ((Left.High ^ Right.High) & (Left.High ^ Difference.High) & XRT_INT128_SIGN) != 0 ) {
		return XINT128_OVERFLOW;
	}
	*pResult = __xrtWideSigned(Difference);
	return XINT128_OK;
}

XRT_API xint128status xrtInt128Mul(const xint128* pLeft, const xint128* pRight, xint128* pResult)
{
	xuint128 Product;
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	xuint128 Left = __xrtWideBits(*pLeft), Right = __xrtWideBits(*pRight);
	bool bNegative = __xrtWideNegative(Left) != __xrtWideNegative(Right);
	if ( !__xrtWideMultiply(__xrtWideMagnitude(Left), __xrtWideMagnitude(Right), &Product) ||
		 (__xrtWideCompare(Product, __xrtWideSignedLimit(bNegative)) > 0) ) {
		return XINT128_OVERFLOW;
	}
	*pResult = __xrtWideSigned(bNegative ? __xrtWideNeg(Product) : Product);
	return XINT128_OK;
}

XRT_API xint128status xrtInt128Neg(const xint128* pValue, xint128* pResult)
{
	const xint128 Zero = { 0, 0 };
	return xrtInt128Sub(&Zero, pValue, pResult);
}

XRT_API xint128status xrtUInt128Add(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	xuint128 Sum = __xrtWideAdd(*pLeft, *pRight);
	if ( __xrtWideCompare(Sum, *pLeft) < 0 ) return XINT128_OVERFLOW;
	*pResult = Sum;
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128Sub(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( __xrtWideCompare(*pLeft, *pRight) < 0 ) return XINT128_OVERFLOW;
	*pResult = __xrtWideSub(*pLeft, *pRight);
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128Mul(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult)
{
	if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT;
	return __xrtWideMultiply(*pLeft, *pRight, pResult) ? XINT128_OK : XINT128_OVERFLOW;
}

static bool __xrtWideValidDivOutputs(const void* pQuotient, const void* pRemainder, size_t iSize)
{
	return (pQuotient || pRemainder) &&
		(!pQuotient || !pRemainder || !__xrtRangesOverlap(pQuotient, iSize, pRemainder, iSize));
}

XRT_API xint128status xrtUInt128DivRem(const xuint128* pLeft, const xuint128* pRight,
	xuint128* pQuotient, xuint128* pRemainder)
{
	xuint128 Quotient, Remainder;
	if ( !pLeft || !pRight || !__xrtWideValidDivOutputs(pQuotient, pRemainder, sizeof(Quotient)) ) {
		return XINT128_INVALID_ARGUMENT;
	}
	if ( __xrtWideZero(*pRight) ) return XINT128_DIVISION_BY_ZERO;
	__xrtWideDivide(*pLeft, *pRight, &Quotient, &Remainder);
	if ( pQuotient ) *pQuotient = Quotient;
	if ( pRemainder ) *pRemainder = Remainder;
	return XINT128_OK;
}

XRT_API xint128status xrtInt128DivRem(const xint128* pLeft, const xint128* pRight,
	xint128* pQuotient, xint128* pRemainder)
{
	xuint128 Quotient, Remainder;
	if ( !pLeft || !pRight || !__xrtWideValidDivOutputs(pQuotient, pRemainder, sizeof(*pQuotient)) ) {
		return XINT128_INVALID_ARGUMENT;
	}
	xuint128 Left = __xrtWideBits(*pLeft), Right = __xrtWideBits(*pRight);
	if ( __xrtWideZero(Right) ) return XINT128_DIVISION_BY_ZERO;
	bool bLeftNegative = __xrtWideNegative(Left);
	bool bNegative = bLeftNegative != __xrtWideNegative(Right);
	__xrtWideDivide(__xrtWideMagnitude(Left), __xrtWideMagnitude(Right), &Quotient, &Remainder);
	if ( __xrtWideCompare(Quotient, __xrtWideSignedLimit(bNegative)) > 0 ) return XINT128_OVERFLOW;
	if ( pQuotient ) *pQuotient = __xrtWideSigned(bNegative ? __xrtWideNeg(Quotient) : Quotient);
	if ( pRemainder ) *pRemainder = __xrtWideSigned(bLeftNegative ? __xrtWideNeg(Remainder) : Remainder);
	return XINT128_OK;
}

XRT_API xint128status xrtInt128ShiftLeft(const xint128* pValue, uint64 iBits, xint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( iBits >= 128u ) return XINT128_INVALID_SHIFT;
	xuint128 Bits = __xrtWideBits(*pValue);
	if ( __xrtWideCompare(Bits, __xrtWideRight(__xrtWideSignedLimit(false), (uint32)iBits)) > 0 ) {
		return XINT128_OVERFLOW;
	}
	*pResult = __xrtWideSigned(__xrtWideLeft(Bits, (uint32)iBits));
	return XINT128_OK;
}

XRT_API xint128status xrtInt128ShiftRight(const xint128* pValue, uint64 iBits, xint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( iBits >= 128u ) return XINT128_INVALID_SHIFT;
	xuint128 Bits = __xrtWideBits(*pValue);
	xuint128 Shifted = __xrtWideRight(Bits, (uint32)iBits);
	if ( __xrtWideNegative(Bits) ) {
		xuint128 Mask = __xrtWideRight((xuint128){ UINT64_MAX, UINT64_MAX }, (uint32)iBits);
		Shifted.Low |= ~Mask.Low;
		Shifted.High |= ~Mask.High;
	}
	*pResult = __xrtWideSigned(Shifted);
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128ShiftLeft(const xuint128* pValue, uint64 iBits, xuint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( iBits >= 128u ) return XINT128_INVALID_SHIFT;
	xuint128 Shifted = __xrtWideLeft(*pValue, (uint32)iBits);
	if ( __xrtWideCompare(__xrtWideRight(Shifted, (uint32)iBits), *pValue) != 0 ) {
		return XINT128_OVERFLOW;
	}
	*pResult = Shifted;
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128ShiftRight(const xuint128* pValue, uint64 iBits, xuint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( iBits >= 128u ) return XINT128_INVALID_SHIFT;
	*pResult = __xrtWideRight(*pValue, (uint32)iBits);
	return XINT128_OK;
}

#define XRT_WIDE_BITWISE(Name, Type, Op) \
	XRT_API xint128status Name(const Type* pLeft, const Type* pRight, Type* pResult) \
	{ \
		if ( !pLeft || !pRight || !pResult ) return XINT128_INVALID_ARGUMENT; \
		*pResult = (Type){ pLeft->Low Op pRight->Low, pLeft->High Op pRight->High }; \
		return XINT128_OK; \
	}

XRT_WIDE_BITWISE(xrtInt128And, xint128, &)
XRT_WIDE_BITWISE(xrtInt128Or, xint128, |)
XRT_WIDE_BITWISE(xrtInt128Xor, xint128, ^)
XRT_WIDE_BITWISE(xrtUInt128And, xuint128, &)
XRT_WIDE_BITWISE(xrtUInt128Or, xuint128, |)
XRT_WIDE_BITWISE(xrtUInt128Xor, xuint128, ^)
#undef XRT_WIDE_BITWISE

XRT_API xint128status xrtInt128Not(const xint128* pValue, xint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	*pResult = (xint128){ ~pValue->Low, ~pValue->High };
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128Not(const xuint128* pValue, xuint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	*pResult = (xuint128){ ~pValue->Low, ~pValue->High };
	return XINT128_OK;
}

XRT_API xint128status xrtInt128FromInt64(int64 iValue, xint128* pResult)
{
	if ( !pResult ) return XINT128_INVALID_ARGUMENT;
	*pResult = (xint128){ (uint64)iValue, iValue < 0 ? UINT64_MAX : 0 };
	return XINT128_OK;
}

XRT_API xint128status xrtInt128ToInt64(const xint128* pValue, int64* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( (pValue->High == 0) && (pValue->Low < XRT_INT128_SIGN) ) {
		*pResult = (int64)pValue->Low;
	} else if ( (pValue->High == UINT64_MAX) && (pValue->Low >= XRT_INT128_SIGN) ) {
		*pResult = INT64_MIN + (int64)(pValue->Low - XRT_INT128_SIGN);
	} else {
		return XINT128_OVERFLOW;
	}
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128FromUInt64(uint64 iValue, xuint128* pResult)
{
	if ( !pResult ) return XINT128_INVALID_ARGUMENT;
	*pResult = (xuint128){ iValue, 0 };
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128ToUInt64(const xuint128* pValue, uint64* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( pValue->High != 0 ) return XINT128_OVERFLOW;
	*pResult = pValue->Low;
	return XINT128_OK;
}

XRT_API xint128status xrtInt128FromUInt128(const xuint128* pValue, xint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	if ( __xrtWideNegative(*pValue) ) return XINT128_OVERFLOW;
	*pResult = __xrtWideSigned(*pValue);
	return XINT128_OK;
}

XRT_API xint128status xrtUInt128FromInt128(const xint128* pValue, xuint128* pResult)
{
	if ( !pValue || !pResult ) return XINT128_INVALID_ARGUMENT;
	xuint128 Bits = __xrtWideBits(*pValue);
	if ( __xrtWideNegative(Bits) ) return XINT128_OVERFLOW;
	*pResult = Bits;
	return XINT128_OK;
}

#undef XRT_INTERNAL_NATIVE_WIDE_DIVISION
#endif
