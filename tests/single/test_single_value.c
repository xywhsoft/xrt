#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 单头文件必须独立提供标量、字符串和哈希能力。 */
int main(void)
{
	xvalue* pValue = xrtValueString(XRT_STR_LITERAL("single"));
	xvalue* pEqual = xrtValueString(XRT_STR_LITERAL("single"));
	xvalue* pUnsigned = xrtValueUInt(UINT64_MAX);
	xvalue* pCurrency = xrtValueCurrency(INT64_MIN);
	xvalue* pWide = xrtValueUInt128(&(xuint128){ 17, 1 });
	xstrview Text;
	xcurrency Amount;
	xuint128 Wide;
	uint64 iUnsigned;
	uint64 iHash;
	int iResult = 0;

	if ( (pValue == NULL) || (pEqual == NULL) || (pUnsigned == NULL) ||
		!xrtValueGetString(pValue, &Text) ||
		!xrtValueGetUInt(pUnsigned, &iUnsigned) || (iUnsigned != UINT64_MAX) ||
		!xrtValueGetCurrency(pCurrency, &Amount) || (Amount != INT64_MIN) ||
		!xrtValueGetUInt128(pWide, &Wide) || (Wide.Low != 17) || (Wide.High != 1) ||
		(Text.Size != 6) ||
		!xrtValueHash(pValue, &iHash) ||
		!xrtValueScalarEqual(pValue, pEqual) ) {
		iResult = 1;
	}
	if ( pWide && (sizeof(pWide->Data) < sizeof(Wide)) ) {
		xrtClearError();
		if ( xrtValueGetUInt128(pWide, (xuint128*)(pWide + 1)) ||
			 (xrtErrorKind(xrtGetError()) != XERR_ARGUMENT) ) iResult = 1;
		xrtClearError();
	}
	xrtValueRelease(pWide);
	xrtValueRelease(pCurrency);
	xrtValueRelease(pUnsigned);
	xrtValueRelease(pEqual);
	xrtValueRelease(pValue);
	return iResult;
}
