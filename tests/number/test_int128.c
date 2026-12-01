#include "../test.h"

static void testWideText(void)
{
	const xstrview Minimum = XRT_STR_LITERAL("-170141183460469231731687303715884105728");
	const xstrview Maximum = XRT_STR_LITERAL("340282366920938463463374607431768211455");
	xint128 Signed;
	xuint128 Unsigned, Reparsed;
	char Buffer[XRT_INT128_TEXT_CAPACITY];
	size_t iSize;

	testRequire(sizeof(Signed) == 16u && sizeof(Unsigned) == 16u, "wide ABI");
	testRequire(xrtInt128Parse(Minimum, 10, 0, &Signed) && Signed.Low == 0 &&
		Signed.High == (UINT64_C(1) << 63u), "parse signed minimum");
	testRequire(xrtInt128Write(&Signed, 10, Buffer, sizeof(Buffer), &iSize, 0) &&
		iSize == Minimum.Size && strcmp(Buffer, Minimum.Data) == 0, "write signed minimum");
	testRequire(xrtUInt128Parse(Maximum, 10, 0, &Unsigned) &&
		Unsigned.High == UINT64_MAX && Unsigned.Low == UINT64_MAX, "parse unsigned maximum");
	testRequire(xrtUInt128Write(&(xuint128){ UINT64_MAX, 0 }, 10,
		Buffer, sizeof(Buffer), &iSize, 0) && strcmp(Buffer, "18446744073709551615") == 0 &&
		xrtUInt128Write(&(xuint128){ 0, 1 }, 10,
		Buffer, sizeof(Buffer), &iSize, 0) && strcmp(Buffer, "18446744073709551616") == 0,
		"decimal formatting at the word boundary");
	testRequire(xrtUInt128Write(&(xuint128){ UINT64_C(5076944270305263616), UINT64_C(54210108624) },
		10, Buffer, sizeof(Buffer), &iSize, 0) &&
		strcmp(Buffer, "1000000000000000000000000000000") == 0, "zero-filled decimal blocks");
	for ( uint32 iBase = 2; iBase <= 36; ++iBase ) {
		testRequire(xrtUInt128Write(&Unsigned, iBase, Buffer, sizeof(Buffer), &iSize, XNUMBER_UPPER) &&
			xrtUInt128Parse((xstrview){ Buffer, iSize }, iBase, 0, &Reparsed) &&
			xrtUInt128Compare(&Unsigned, &Reparsed) == 0, "uint128 all-base round trip");
	}
	testRequire(xrtInt128Write(&Signed, 2, Buffer, sizeof(Buffer), &iSize, XNUMBER_PREFIX) &&
		iSize == sizeof(Buffer) - 1u && memcmp(Buffer, "-0b1", 4u) == 0, "maximum text size");
	testRequire(xrtUInt128Parse(XRT_STR_LITERAL(" 0x1_0000000000000000 "), 0,
		XNUMBER_PARSE_SPACE | XNUMBER_PARSE_PREFIX | XNUMBER_PARSE_SEPARATOR, &Unsigned) &&
		Unsigned.High == 1 && Unsigned.Low == 0, "shared integer grammar");
	testRequire(!xrtUInt128Parse(XRT_STR_LITERAL("340282366920938463463374607431768211456"),
		10, 0, &Unsigned) && Unsigned.High == 1 && Unsigned.Low == 0 &&
		xrtErrorKind(xrtGetError()) == XERR_RANGE, "uint128 range");
	xrtClearError();
	testRequire(!xrtUInt128Parse(XRT_STR_LITERAL("1\0_1"), 10, XNUMBER_PARSE_SEPARATOR, &Unsigned) &&
		xrtErrorKind(xrtGetError()) == XERR_PROTOCOL, "embedded NUL");
	xrtClearError();
}

static void testWideArithmetic(void)
{
	const xint128 Min = { 0, UINT64_C(1) << 63u };
	const xint128 NegativeOne = { UINT64_MAX, UINT64_MAX };
	const xint128 Three = { 3, 0 };
	const xuint128 One = { 1, 0 }, Max = { UINT64_MAX, UINT64_MAX }, Wide = { 7, 1 };
	xint128 Signed = Three, Remainder;
	xuint128 Result = One, Other;
	int64 iSmall = 0;

	testRequire(xrtUInt128Add(&One, &(xuint128){ UINT64_MAX, 0 }, &Result) == XINT128_OK &&
		Result.Low == 0 && Result.High == 1, "carry across words");
	testRequire(xrtUInt128Add(&One, &Max, &Result) == XINT128_OVERFLOW &&
		Result.Low == 0 && Result.High == 1, "add preserves output on overflow");
	testRequire(xrtUInt128Mul(&(xuint128){ 0, 1 }, &Wide, &Result) == XINT128_OVERFLOW,
		"unsigned multiplication overflow");
	testRequire(xrtUInt128DivRem(&Max, &Wide, &Result, &Other) == XINT128_OK &&
		Result.High == 0 && Result.Low == UINT64_MAX - 6u &&
		Other.High == 0 && Other.Low == 48, "128-bit divisor with remainder");
	testRequire(xrtUInt128DivRem(&Max, &One, &Result, &Result) == XINT128_INVALID_ARGUMENT,
		"overlapping divrem outputs");
	testRequire(xrtUInt128DivRem(&Max, &(xuint128){0, 0}, NULL, &Other) == XINT128_DIVISION_BY_ZERO,
		"unsigned division by zero");
	testRequire(xrtInt128Neg(&Min, &Signed) == XINT128_OVERFLOW &&
		xrtInt128DivRem(&Min, &NegativeOne, NULL, &Signed) == XINT128_OVERFLOW &&
		xrtInt128Mul(&Min, &NegativeOne, &Signed) == XINT128_OVERFLOW &&
		Signed.Low == 3 && Signed.High == 0, "signed minimum overflow is transactional");
	testRequire(xrtInt128DivRem(&(xint128){ UINT64_MAX - 6u, UINT64_MAX },
		&Three, &Signed, &Remainder) == XINT128_OK &&
		xrtInt128ToInt64(&Signed, &iSmall) == XINT128_OK && iSmall == -2 &&
		Remainder.Low == UINT64_MAX && Remainder.High == UINT64_MAX, "signed division toward zero");
	testRequire(xrtInt128ShiftRight(&Min, 127, &Signed) == XINT128_OK &&
		xrtInt128Compare(&Signed, &NegativeOne) == 0 &&
		xrtInt128ShiftLeft(&Three, 128, &Signed) == XINT128_INVALID_SHIFT &&
		xrtInt128ShiftLeft(&NegativeOne, 0, &Signed) == XINT128_OVERFLOW,
		"signed shifts and sign extension");
	testRequire(xrtUInt128ShiftLeft(&One, 127, &Result) == XINT128_OK &&
		Result.High == Min.High && Result.Low == 0 &&
		xrtUInt128ShiftLeft(&Result, 1, &Result) == XINT128_OVERFLOW &&
		Result.High == Min.High, "unsigned shift and in-place failure");
	testRequire(xrtUInt128Xor(&Max, &One, &Other) == XINT128_OK &&
		Other.High == UINT64_MAX && Other.Low == UINT64_MAX - 1u,
		"unsigned bitwise operation");
}

int main(void)
{
	testWideText();
	testWideArithmetic();
	puts("[PASS] int128");
	return 0;
}
