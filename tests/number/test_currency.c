#include "../test.h"



static void testCurrencyText(void)
{
	static const struct {
		cstr Input;
		xcurrency Value;
		cstr Output;
	} Cases[] = {
		{ "3.1415", 31415, "3.1415" },
		{ "+003.14", 31400, "3.1400" },
		{ "1", 10000, "1.0000" },
		{ "-0.0001", -1, "-0.0001" },
		{ "-0.0000", 0, "0.0000" },
		{ "922337203685477.5807", INT64_MAX, "922337203685477.5807" },
		{ "-922337203685477.5808", INT64_MIN, "-922337203685477.5808" }
	};
	static const cstr Invalid[] = {
		"", "-", ".5", "-.1", "3.", "3.14150", "3..1", " 1", "1 ",
		"3e0", "1,000", "NaN", "1_0", "+-1"
	};
	static const cstr OutOfRange[] = {
		"922337203685477.5808", "-922337203685477.5809", "922337203685478",
		"999999999999999999999999"
	};
	char Text[XRT_CURRENCY_TEXT_CAPACITY];
	size_t iSize;
	xcurrency Value;

	for ( size_t i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i ) {
		xstrview Input = { Cases[i].Input, strlen(Cases[i].Input) };
		testRequire(xrtCurrencyParse(Input, &Value) && Value == Cases[i].Value,
			"parse exact currency");
		testRequire(xrtCurrencyWrite(Value, NULL, 0, &iSize) &&
			iSize == strlen(Cases[i].Output), "query currency size");
		testRequire(xrtCurrencyWrite(Value, Text, sizeof(Text), &iSize) &&
			strcmp(Text, Cases[i].Output) == 0 && Text[iSize] == '\0',
			"format canonical currency");
		str sOwned = xrtCurrencyString(Value);
		testRequire(sOwned && strcmp(sOwned, Text) == 0, "allocated currency text");
		xrtFree(sOwned);
	}
	Value = 42;
	for ( size_t i = 0; i < sizeof(Invalid) / sizeof(Invalid[0]); ++i ) {
		xstrview Input = { Invalid[i], strlen(Invalid[i]) };
		xrtClearError();
		testRequire(!xrtCurrencyParse(Input, &Value) && Value == 42 &&
			xrtErrorKind(xrtGetError()) == XERR_PROTOCOL, "reject malformed currency");
	}
	xrtClearError();
	testRequire(!xrtCurrencyParse(XRT_STR_LITERAL("1\0.0000"), &Value) &&
		Value == 42 && xrtErrorKind(xrtGetError()) == XERR_PROTOCOL,
		"reject embedded NUL");
	for ( size_t i = 0; i < sizeof(OutOfRange) / sizeof(OutOfRange[0]); ++i ) {
		xstrview Input = { OutOfRange[i], strlen(OutOfRange[i]) };
		xrtClearError();
		testRequire(!xrtCurrencyParse(Input, &Value) && Value == 42 &&
			xrtErrorKind(xrtGetError()) == XERR_RANGE, "reject overflowing currency text");
	}
	xrtClearError();
	memset(Text, 'x', sizeof(Text));
	testRequire(!xrtCurrencyWrite(INT64_MIN, Text, sizeof(Text) - 1u, &iSize) &&
		iSize == sizeof(Text) - 1u && Text[0] == 'x' &&
		xrtErrorKind(xrtGetError()) == XERR_RANGE, "short currency buffer");
	xrtClearError();
}



static void testCurrencyArithmetic(void)
{
	const xcurrencyround Zero = XCURRENCY_ROUND_TOWARD_ZERO;
	const xcurrencyround Even = XCURRENCY_ROUND_HALF_EVEN;
	const xcurrencyround Away = XCURRENCY_ROUND_HALF_AWAY_FROM_ZERO;
	xcurrency Result;
	int64 iWhole;

	testRequire(xrtCurrencyFromInt(-3, &Result) && Result == -30000,
		"currency from whole units");
	testRequire(xrtCurrencyToInt(INT64_MAX, Even, &iWhole) &&
		iWhole == INT64_C(922337203685478), "whole conversion retains full range");
	testRequire(xrtCurrencyCompare(INT64_MIN, INT64_MAX) == -1 &&
		xrtCurrencyCompare(INT64_MAX, INT64_MIN) == 1 && xrtCurrencyCompare(1, 1) == 0,
		"currency comparison");
	testRequire(xrtCurrencyAdd(INT64_MAX, INT64_MIN, &Result) && Result == -1 &&
		xrtCurrencySub(INT64_MIN, INT64_MIN, &Result) && Result == 0 &&
		xrtCurrencyNeg(INT64_MAX, &Result) && Result == -INT64_MAX &&
		xrtCurrencyAbs(-31415, &Result) && Result == 31415 &&
		xrtCurrencyMulInt(-31415, -2, &Result) && Result == 62830,
		"exact currency arithmetic");
	testRequire(xrtCurrencyMulRatio(INT64_MIN, INT64_MIN, INT64_MIN, Even, &Result) &&
		Result == INT64_MIN, "wide product and minimum divisor");
	testRequire(xrtCurrencyMulRatio(INT64_MAX, INT64_MAX, INT64_MAX, Away, &Result) &&
		Result == INT64_MAX, "wide product and exact quotient");
	testRequire(xrtCurrencyMulRatio(INT64_MAX, 2, -3, Even, &Result) &&
		Result == -INT64_C(6148914691236517205), "wide product with remainder");
	testRequire(xrtCurrencyMulRatio(-3, 1, 2, Zero, &Result) && Result == -1 &&
		xrtCurrencyMulRatio(-3, 1, 2, Even, &Result) && Result == -2 &&
		xrtCurrencyMulRatio(-5, 1, 2, Even, &Result) && Result == -2 &&
		xrtCurrencyMulRatio(-5, 1, 2, Away, &Result) && Result == -3 &&
		xrtCurrencyMulRatio(0, INT64_MIN, -1, Away, &Result) && Result == 0,
		"amount ratio rounding and signs");
	testRequire(xrtCurrencyRound(31415, 2, Even, &Result) && Result == 31400 &&
		xrtCurrencyRound(-31550, 2, Even, &Result) && Result == -31600 &&
		xrtCurrencyRound(-31450, 2, Even, &Result) && Result == -31400 &&
		xrtCurrencyRound(INT64_MIN, 4, Away, &Result) && Result == INT64_MIN,
		"currency rounding by decimal places");

	Result = 42;
	testRequire(!xrtCurrencyAdd(INT64_MAX, 1, &Result) && Result == 42 &&
		xrtErrorKind(xrtGetError()) == XERR_RANGE, "currency addition overflow");
	testRequire(!xrtCurrencySub(INT64_MIN, 1, &Result) && Result == 42 &&
		!xrtCurrencyNeg(INT64_MIN, &Result) && Result == 42 &&
		!xrtCurrencyAbs(INT64_MIN, &Result) && Result == 42 &&
		!xrtCurrencyFromInt(INT64_MAX, &Result) && Result == 42 &&
		!xrtCurrencyMulInt(INT64_MIN, -1, &Result) && Result == 42 &&
		!xrtCurrencyRound(INT64_MAX, 0, Away, &Result) && Result == 42,
		"currency overflow preserves result");
	xrtClearError();
	testRequire(!xrtCurrencyMulRatio(0, 0, 0, Even, &Result) && Result == 42 &&
		xrtErrorKind(xrtGetError()) == XERR_VALUE, "currency division by zero");
	xrtClearError();
	testRequire(!xrtCurrencyRound(1, 5, Even, &Result) && Result == 42 &&
		xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "invalid rounding precision");
	xrtClearError();
	testRequire(!xrtCurrencyMulRatio(1, 1, 1, (xcurrencyround)-1, &Result) &&
		Result == 42 && xrtErrorKind(xrtGetError()) == XERR_ARGUMENT,
		"invalid currency rounding mode");
	xrtClearError();
}



int main(void)
{
	testCurrencyText();
	testCurrencyArithmetic();
	printf("[PASS] currency\n");
	return 0;
}
