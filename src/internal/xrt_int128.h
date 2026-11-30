#ifndef XRT_INTERNAL_INT128_H
#define XRT_INTERNAL_INT128_H

#include "xrt_number.h"
#include <xrt/int128.h>

#if defined(XRT_FEATURE_INT128)

/* _BitInt is enabled by a build that has verified its arithmetic and linkage. */
#if !defined(XRT_INT128_FORCE_PORTABLE)
	#if defined(__SIZEOF_INT128__) && (__SIZEOF_INT128__ == 16)
		typedef unsigned __int128 xrt_native_uint128;
		#define XRT_INTERNAL_NATIVE_UINT128
	#elif defined(XRT_INT128_USE_BITINT) && defined(__BITINT_MAXWIDTH__) && (__BITINT_MAXWIDTH__ >= 128)
		typedef unsigned _BitInt(128) xrt_native_uint128;
		#define XRT_INTERNAL_NATIVE_UINT128
	#endif
#endif

#define XRT_INT128_SIGN (UINT64_C(1) << 63u)

static inline xuint128 __xrtWideBits(xint128 Value)
{
	return (xuint128){ Value.Low, Value.High };
}

static inline xint128 __xrtWideSigned(xuint128 Value)
{
	return (xint128){ Value.Low, Value.High };
}

static inline bool __xrtWideNegative(xuint128 Value)
{
	return (Value.High & XRT_INT128_SIGN) != 0;
}

static inline bool __xrtWideZero(xuint128 Value)
{
	return (Value.Low | Value.High) == 0;
}

static inline int32 __xrtWideCompare(xuint128 Left, xuint128 Right)
{
	if ( Left.High != Right.High ) {
		return Left.High < Right.High ? -1 : 1;
	}
	return (Left.Low > Right.Low) - (Left.Low < Right.Low);
}

#if defined(XRT_INTERNAL_NATIVE_UINT128)
static inline xrt_native_uint128 __xrtWideNative(xuint128 Value)
{
	return ((xrt_native_uint128)Value.High << 64u) | Value.Low;
}

static inline xuint128 __xrtWideSplit(xrt_native_uint128 Value)
{
	return (xuint128){ (uint64)Value, (uint64)(Value >> 64u) };
}
#endif

static inline xuint128 __xrtWideAdd(xuint128 Left, xuint128 Right)
{
	#if defined(XRT_INTERNAL_NATIVE_UINT128)
		return __xrtWideSplit(__xrtWideNative(Left) + __xrtWideNative(Right));
	#else
		uint64 iLow = Left.Low + Right.Low;
		return (xuint128){ iLow, Left.High + Right.High + (iLow < Left.Low) };
	#endif
}

static inline xuint128 __xrtWideSub(xuint128 Left, xuint128 Right)
{
	#if defined(XRT_INTERNAL_NATIVE_UINT128)
		return __xrtWideSplit(__xrtWideNative(Left) - __xrtWideNative(Right));
	#else
		return (xuint128){ Left.Low - Right.Low, Left.High - Right.High - (Left.Low < Right.Low) };
	#endif
}

static inline xuint128 __xrtWideNeg(xuint128 Value)
{
	return __xrtWideSub((xuint128){ 0, 0 }, Value);
}

static inline xuint128 __xrtWideMagnitude(xuint128 Value)
{
	return __xrtWideNegative(Value) ? __xrtWideNeg(Value) : Value;
}

static inline xuint128 __xrtWideSignedLimit(bool bNegative)
{
	return bNegative ? (xuint128){ 0, XRT_INT128_SIGN } :
		(xuint128){ UINT64_MAX, XRT_INT128_SIGN - 1u };
}

/* Internal shifts take a validated count in 0..127. */
static inline xuint128 __xrtWideLeft(xuint128 Value, uint32 iBits)
{
	#if defined(XRT_INTERNAL_NATIVE_UINT128)
		return __xrtWideSplit(__xrtWideNative(Value) << iBits);
	#else
		if ( iBits == 0 ) return Value;
		if ( iBits >= 64u ) return (xuint128){ 0, Value.Low << (iBits - 64u) };
		return (xuint128){ Value.Low << iBits, (Value.High << iBits) | (Value.Low >> (64u - iBits)) };
	#endif
}

static inline xuint128 __xrtWideRight(xuint128 Value, uint32 iBits)
{
	#if defined(XRT_INTERNAL_NATIVE_UINT128)
		return __xrtWideSplit(__xrtWideNative(Value) >> iBits);
	#else
		if ( iBits == 0 ) return Value;
		if ( iBits >= 64u ) return (xuint128){ Value.High >> (iBits - 64u), 0 };
		return (xuint128){ (Value.Low >> iBits) | (Value.High << (64u - iBits)), Value.High >> iBits };
	#endif
}

static inline xuint128 __xrtWideMul64(uint64 iLeft, uint64 iRight)
{
	#if defined(XRT_INTERNAL_NATIVE_UINT128)
		return __xrtWideSplit((xrt_native_uint128)iLeft * iRight);
	#else
		uint64 iLeftLow = (uint32)iLeft, iLeftHigh = iLeft >> 32u;
		uint64 iRightLow = (uint32)iRight, iRightHigh = iRight >> 32u;
		uint64 iLow = iLeftLow * iRightLow;
		uint64 iMiddle = iLeftHigh * iRightLow + (iLow >> 32u);
		uint64 iCross = iLeftLow * iRightHigh + (uint32)iMiddle;
		return (xuint128){ (iCross << 32u) | (uint32)iLow,
			iLeftHigh * iRightHigh + (iMiddle >> 32u) + (iCross >> 32u) };
	#endif
}

/* Full 128 by 64 product. The return value holds bits 128..191. */
static inline uint64 __xrtWideMulWord(xuint128 Value, uint64 iFactor, xuint128* pLow)
{
	xuint128 Low = __xrtWideMul64(Value.Low, iFactor);
	xuint128 High = __xrtWideMul64(Value.High, iFactor);
	pLow->Low = Low.Low;
	pLow->High = Low.High + High.Low;
	return High.High + (pLow->High < Low.High);
}

/* Divide (High:Low) by Word with High < Word. Only the quotient's low word fits. */
uint64 __xrtWideDivWord(uint64 iHigh, uint64 iLow, uint64 iWord, uint64* pRemainder);
void __xrtWideDivide(xuint128 Left, xuint128 Right, xuint128* pQuotient, xuint128* pRemainder);
bool __xrtWideMultiply(xuint128 Left, xuint128 Right, xuint128* pProduct);
bool __xrtWideAppendDigit(xuint128* pValue, uint32 iBase, uint32 iDigit, xuint128 Limit);
char* __xrtWideDigits(xuint128 Value, uint32 iBase, bool bUpper, char* sEnd);

#endif
#endif
