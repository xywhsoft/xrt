#include "../test.h"

static void testLongCurrencyText(void)
{
	static const cstr Cases[] = {
		"17014118346046923173168730371588410.5727",
		"-17014118346046923173168730371588410.5728",
		"1000000000000000.0001", "-0.0001", "0.0000", "0.1234", "-0.1234"
	};
	xlongcurrency Amount;
	char Buffer[XRT_LONG_CURRENCY_TEXT_CAPACITY];
	size_t Size;

	for ( size_t i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i ) {
		xstrview Expected = { Cases[i], strlen(Cases[i]) };
		testRequire(xrtLongCurrencyParse(Expected, &Amount) &&
			xrtLongCurrencyWrite(&Amount, NULL, 0, &Size) && Size == Expected.Size &&
			xrtLongCurrencyWrite(&Amount, Buffer, sizeof(Buffer), &Size) &&
			Size == Expected.Size && strcmp(Buffer, Expected.Data) == 0,
			"long currency exact round trip");
		str sOwned = xrtLongCurrencyString(&Amount);
		testRequire(sOwned && strcmp(sOwned, Buffer) == 0, "owned currency text");
		xrtFree(sOwned);
	}
	xlongcurrency Previous = Amount;
	testRequire(!xrtLongCurrencyParse(XRT_STR_LITERAL("17014118346046923173168730371588410.5728"),
		&Amount) && xrtErrorKind(xrtGetError()) == XERR_RANGE &&
		xrtLongCurrencyCompare(&Amount, &Previous) == 0, "long currency parse overflow");
	xrtClearError();
	testRequire(!xrtLongCurrencyParse(XRT_STR_LITERAL("3.14150"), &Amount) &&
		xrtErrorKind(xrtGetError()) == XERR_PROTOCOL, "extra precision is rejected");
	xrtClearError();
	testRequire(xrtLongCurrencyParse(XRT_STR_LITERAL("-0.0"), &Amount) &&
		Amount.Raw.Low == 0 && Amount.Raw.High == 0, "negative zero normalized");
}

static void testLongCurrencyArithmetic(void)
{
	const xlongcurrency Min = { { 0, UINT64_C(1) << 63u } };
	const xlongcurrency Max = { { UINT64_MAX, INT64_MAX } };
	xlongcurrency Amount = { { 11, 0 } };
	xcurrency Small = 0;
	xint128 Whole;

	testRequire(xrtLongCurrencyRound(&Min, 4, XCURRENCY_ROUND_HALF_EVEN, &Amount) == XINT128_OK &&
		xrtLongCurrencyCompare(&Amount, &Min) == 0 &&
		xrtLongCurrencyRound(&Max, 4, (xcurrencyround)-1, &Amount) == XINT128_INVALID_ARGUMENT &&
		xrtLongCurrencyCompare(&Amount, &Min) == 0, "full precision rounding validates its mode");
	testRequire(xrtLongCurrencyMulInt(&Amount, 1, &Amount) == XINT128_OK &&
		xrtLongCurrencyCompare(&Amount, &Min) == 0 &&
		xrtLongCurrencyMulInt(&Amount, -1, &Amount) == XINT128_OVERFLOW &&
		xrtLongCurrencyCompare(&Amount, &Min) == 0, "in-place scalar multiply at the signed limit");
	testRequire(xrtLongCurrencyMulRatio(&Min, INT64_MIN, INT64_MIN,
		XCURRENCY_ROUND_HALF_EVEN, &Amount) == XINT128_OK &&
		xrtLongCurrencyCompare(&Amount, &Min) == 0, "192-bit product with fitting negative result");
	testRequire(xrtLongCurrencyMulRatio(&Max, INT64_MAX, INT64_MAX,
		XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO, &Amount) == XINT128_OK &&
		xrtLongCurrencyCompare(&Amount, &Max) == 0, "192-bit product with fitting positive result");
	testRequire(xrtLongCurrencyMulInt(&Max, 2, &Amount) == XINT128_OVERFLOW &&
		xrtLongCurrencyMulRatio(&Max, 1, 0, XCURRENCY_ROUND_TOWARD_ZERO, &Amount) ==
			XINT128_DIVISION_BY_ZERO &&
		xrtLongCurrencyNeg(&Min, &Amount) == XINT128_OVERFLOW &&
		xrtLongCurrencyCompare(&Amount, &Max) == 0, "long currency errors preserve result");
	testRequire(xrtLongCurrencyRound(&Max, 0, XCURRENCY_ROUND_TOWARD_ZERO, &Amount) == XINT128_OK &&
		xrtLongCurrencyToInt(&Amount, XCURRENCY_ROUND_TOWARD_ZERO, &Whole) == XINT128_OK &&
		Whole.High != 0, "round and convert huge whole units");
	testRequire(xrtLongCurrencyFromInt(&Whole, &Amount) == XINT128_OK &&
		xrtLongCurrencyToCurrency(&Amount, &Small) == XINT128_OVERFLOW && Small == 0,
		"failed narrowing preserves output");
	testRequire(xrtLongCurrencyFromCurrency(INT64_MIN, &Amount) == XINT128_OK &&
		xrtLongCurrencyToCurrency(&Amount, &Small) == XINT128_OK && Small == INT64_MIN,
		"widening preserves raw units");
	testRequire(xrtLongCurrencyFromCurrency(-5, &Amount) == XINT128_OK &&
		xrtLongCurrencyMulRatio(&Amount, 1, 2, XCURRENCY_ROUND_HALF_EVEN, &Amount) == XINT128_OK &&
		xrtLongCurrencyToCurrency(&Amount, &Small) == XINT128_OK && Small == -2,
		"negative tie, in-place amount");
	testRequire(xrtLongCurrencyFromCurrency(-5, &Amount) == XINT128_OK &&
		xrtLongCurrencyMulRatio(&Amount, 1, 2, XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO, &Amount) == XINT128_OK &&
		xrtLongCurrencyToCurrency(&Amount, &Small) == XINT128_OK && Small == -3,
		"negative tie away from zero");
}

int main(void)
{
	testLongCurrencyText();
	testLongCurrencyArithmetic();
	puts("[PASS] long currency");
	return 0;
}
