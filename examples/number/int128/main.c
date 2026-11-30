#include <stdio.h>
#include <xrt.h>

int main(void)
{
	xint128 First, Result;
	xint128 Second = { 3, 0 };
	char Text[XRT_INT128_TEXT_CAPACITY];
	size_t Size;

	if ( !xrtInt128Parse(XRT_STR_LITERAL("18446744073709551616"), 10, 0, &First) ||
		 (xrtInt128Mul(&First, &Second, &Result) != XINT128_OK) ||
		 !xrtInt128Write(&Result, 10, Text, sizeof(Text), &Size, 0) ) return 1;
	puts(Text);
	return 0;
}
