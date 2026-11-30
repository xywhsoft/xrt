#include <stdio.h>
#include <xrt.h>

int main(void)
{
	xlongcurrency Balance, Fee, Total;
	char Text[XRT_LONG_CURRENCY_TEXT_CAPACITY];
	size_t Size;

	if ( !xrtLongCurrencyParse(XRT_STR_LITERAL("1000000000000000.0001"), &Balance) ||
		 (xrtLongCurrencyMulRatio(&Balance, 1, 100, XCURRENCY_ROUND_HALF_EVEN, &Fee) != XINT128_OK) ||
		 (xrtLongCurrencyAdd(&Balance, &Fee, &Total) != XINT128_OK) ||
		 !xrtLongCurrencyWrite(&Total, Text, sizeof(Text), &Size) ) return 1;
	puts(Text);
	return 0;
}
