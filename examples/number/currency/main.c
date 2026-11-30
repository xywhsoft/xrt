#include <stdio.h>
#include <string.h>
#include <xrt.h>



int main(void)
{
	xcurrency Unit, Subtotal, Fee, Total, Rounded, Reference, Refund, RefundSize;
	int64 iWhole;
	char Text[XRT_CURRENCY_TEXT_CAPACITY];
	size_t iSize;
	const xcurrencyround Round = XCURRENCY_ROUND_HALF_EVEN;

	if ( !xrtCurrencyParse(XRT_STR_LITERAL("3.1415"), &Unit) ||
		 !xrtCurrencyMulInt(Unit, 3, &Subtotal) ||
		 !xrtCurrencyMulRatio(Subtotal, 5, 100, Round, &Fee) ||
		 !xrtCurrencyAdd(Subtotal, Fee, &Total) ||
		 !xrtCurrencyRound(Total, 2, Round, &Rounded) ||
		 !xrtCurrencyToInt(Rounded, Round, &iWhole) ||
		 !xrtCurrencyFromInt(iWhole, &Reference) ||
		 (xrtCurrencyCompare(Rounded, Reference) != -1) ||
		 !xrtCurrencySub(Total, Subtotal, &Fee) ||
		 !xrtCurrencyNeg(Total, &Refund) ||
		 !xrtCurrencyAbs(Refund, &RefundSize) ||
		 !xrtCurrencyWrite(Rounded, Text, sizeof(Text), &iSize) ) {
		return 1;
	}
	str sReceipt = xrtCurrencyString(Rounded);
	if ( !sReceipt ) {
		return 2;
	}
	bool bMatches = (iSize == 6u) && (strcmp(Text, "9.9000") == 0) &&
		(strcmp(sReceipt, Text) == 0) && (Fee == 4712) && (RefundSize == Total);
	if ( bMatches ) {
		printf("total: %s\n", sReceipt);
	}
	xrtFree(sReceipt);
	return bMatches ? 0 : 3;
}
