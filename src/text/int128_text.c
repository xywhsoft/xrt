#include "../internal/xrt_int128.h"

#if defined(XRT_FEATURE_INT128)

bool __xrtWideAppendDigit(xuint128* pValue, uint32 iBase, uint32 iDigit, xuint128 Limit)
{
	xuint128 Product;
	if ( __xrtWideMulWord(*pValue, iBase, &Product) != 0 ) return false;
	xuint128 Result = __xrtWideAdd(Product, (xuint128){ iDigit, 0 });
	if ( (__xrtWideCompare(Result, Product) < 0) ||
		 (__xrtWideCompare(Result, Limit) > 0) ) return false;
	*pValue = Result;
	return true;
}

char* __xrtWideDigits(xuint128 Value, uint32 iBase, bool bUpper, char* sEnd)
{
	cstr sDigits = bUpper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ" :
		"0123456789abcdefghijklmnopqrstuvwxyz";
	while ( Value.High != 0 ) {
		uint64 iDigit;
		uint32 iDivisor = iBase == 10 ? UINT32_C(1000000000) : iBase;
		Value.Low = __xrtWideDivWord(Value.High % iDivisor, Value.Low, iDivisor, &iDigit);
		Value.High /= iDivisor;
		if ( iBase == 10 ) {
			/* Every block below the most significant one has exactly nine digits. */
			uint32 iBlock = (uint32)iDigit;
			for ( uint32 i = 0; i < 9u; ++i ) {
				*--sEnd = (char)('0' + iBlock % 10u);
				iBlock /= 10u;
			}
		} else {
			*--sEnd = sDigits[iDigit];
		}
	}
	do {
		*--sEnd = sDigits[Value.Low % iBase];
		Value.Low /= iBase;
	} while ( Value.Low != 0 );
	return sEnd;
}

static bool __xrtWideParse(xstrview Text, uint32 iBase, uint32 iFlags,
	bool bSigned, xuint128* pBits)
{
	cstr sOperation = bSigned ? "int128-parse" : "uint128-parse";
	xstrview Trimmed;
	size_t i = 0;
	bool bNegative = false, bDigit = false;
	xuint128 Value = { 0, 0 };

	if ( !__xrtNumberTrim(Text, iFlags, &Trimmed, sOperation) ) return false;
	if ( Trimmed.Size && ((Trimmed.Data[0] == '-') || (Trimmed.Data[0] == '+')) ) {
		if ( !bSigned ) goto Invalid;
		bNegative = Trimmed.Data[0] == '-';
		++i;
	}
	if ( !__xrtNumberBasePrefix(Trimmed, &i, &iBase, iFlags, sOperation) ) return false;
	xuint128 Limit = bSigned ? __xrtWideSignedLimit(bNegative) :
		(xuint128){ UINT64_MAX, UINT64_MAX };
	for ( ; i < Trimmed.Size; ++i ) {
		uint8 iByte = (uint8)Trimmed.Data[i];
		uint32 iDigit;
		if ( (iByte == (uint8)'_') && (iFlags & XNUMBER_PARSE_SEPARATOR) ) {
			if ( !bDigit ) goto Invalid;
			bDigit = false;
			continue;
		}
		if ( !__xrtNumberDigit(iByte, &iDigit) || (iDigit >= iBase) ) goto Invalid;
		if ( !__xrtWideAppendDigit(&Value, iBase, iDigit, Limit) ) {
			__xrtNumberError(XERR_RANGE, XNUMBER_ERROR_RANGE,
				sOperation, "integer text is outside the destination range");
			return false;
		}
		bDigit = true;
	}
	if ( !bDigit ) goto Invalid;
	*pBits = bNegative ? __xrtWideNeg(Value) : Value;
	return true;

Invalid:
	__xrtNumberError(XERR_PROTOCOL, XNUMBER_ERROR_FORMAT, sOperation,
		"expected an integer with valid digits and separators");
	return false;
}

XRT_API bool xrtInt128Parse(xstrview Text, uint32 iBase, uint32 iFlags, xint128* pValue)
{
	xuint128 Bits;
	if ( !pValue ) { __xrtErrorSetInvalidArgument(); return false; }
	if ( !__xrtWideParse(Text, iBase, iFlags, true, &Bits) ) return false;
	*pValue = __xrtWideSigned(Bits);
	return true;
}

XRT_API bool xrtUInt128Parse(xstrview Text, uint32 iBase, uint32 iFlags, xuint128* pValue)
{
	if ( !pValue ) { __xrtErrorSetInvalidArgument(); return false; }
	return __xrtWideParse(Text, iBase, iFlags, false, pValue);
}

static bool __xrtWideWrite(xuint128 Magnitude, bool bNegative, uint32 iBase, uint32 iFlags,
	char* sOutput, size_t iCapacity, size_t* pOutputSize)
{
	char Buffer[XRT_INT128_TEXT_CAPACITY];
	char* sEnd = Buffer + sizeof(Buffer);
	size_t iPrefix;

	if ( !pOutputSize || (!sOutput && iCapacity) ||
		 (sOutput && __xrtRangesOverlap(pOutputSize, sizeof(*pOutputSize), sOutput, iCapacity)) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( !__xrtNumberWriteConfig(iBase, iFlags, &iPrefix, "int128-write") ) return false;
	bool bUpper = (iFlags & XNUMBER_UPPER) != 0;
	char* sText = __xrtWideDigits(Magnitude, iBase, bUpper, sEnd);
	if ( iPrefix ) {
		cstr sPrefixes = bUpper ? "BOX" : "box";
		*--sText = sPrefixes[iBase == 2u ? 0 : (iBase == 8u ? 1 : 2)];
		*--sText = '0';
	}
	if ( bNegative || (iFlags & XNUMBER_PLUS) ) *--sText = bNegative ? '-' : '+';
	return __xrtNumberWriteResult(sText, (size_t)(sEnd - sText),
		sOutput, iCapacity, pOutputSize);
}

XRT_API bool xrtInt128Write(const xint128* pValue, uint32 iBase,
	char* sOutput, size_t iCapacity, size_t* pOutputSize, uint32 iFlags)
{
	if ( !pValue ) { __xrtErrorSetInvalidArgument(); return false; }
	xuint128 Bits = __xrtWideBits(*pValue);
	return __xrtWideWrite(__xrtWideMagnitude(Bits), __xrtWideNegative(Bits),
		iBase, iFlags, sOutput, iCapacity, pOutputSize);
}

XRT_API bool xrtUInt128Write(const xuint128* pValue, uint32 iBase,
	char* sOutput, size_t iCapacity, size_t* pOutputSize, uint32 iFlags)
{
	if ( !pValue ) { __xrtErrorSetInvalidArgument(); return false; }
	return __xrtWideWrite(*pValue, false, iBase, iFlags, sOutput, iCapacity, pOutputSize);
}

XRT_API str xrtInt128String(const xint128* pValue, uint32 iBase, uint32 iFlags)
{
	char Buffer[XRT_INT128_TEXT_CAPACITY];
	size_t iSize;
	if ( !xrtInt128Write(pValue, iBase, Buffer, sizeof(Buffer), &iSize, iFlags) ) return NULL;
	str sText = (str)xrtMalloc(iSize + 1u);
	if ( sText ) memcpy(sText, Buffer, iSize + 1u);
	return sText;
}

XRT_API str xrtUInt128String(const xuint128* pValue, uint32 iBase, uint32 iFlags)
{
	char Buffer[XRT_INT128_TEXT_CAPACITY];
	size_t iSize;
	if ( !xrtUInt128Write(pValue, iBase, Buffer, sizeof(Buffer), &iSize, iFlags) ) return NULL;
	str sText = (str)xrtMalloc(iSize + 1u);
	if ( sText ) memcpy(sText, Buffer, iSize + 1u);
	return sText;
}

#endif
