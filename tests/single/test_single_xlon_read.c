#define XRT_MODULE_XLON_READ
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"



/* 单头文件只选择 XLON 读取根时必须带入扩展标签解析依赖。 */
int main(void)
{
	xvalue* pValue;
	xbytesview Data;
	xcurrency Amount;
	xuint128 Wide;
	int iResult = 1;

	#if !defined(XRT_FEATURE_XLON_READ) || \
		!defined(XRT_FEATURE_VALUE_CONTAINER) || \
		!defined(XRT_FEATURE_CODEC_BASE64) || \
		!defined(XRT_FEATURE_TIME_TEXT) || \
		!defined(XRT_FEATURE_CURRENCY) || \
		!defined(XRT_FEATURE_LONG_CURRENCY) || \
		!defined(XRT_FEATURE_UNICODE) || \
		!defined(XRT_FEATURE_BUFFER)
		#error "XRT_MODULE_XLON_READ did not enable its dependency closure"
	#endif

	pValue = xrtXlonParse(XRT_STR_LITERAL("bytes(\"AQI=\")"));
	if (
		(pValue != NULL) && xrtValueGetBytes(pValue, &Data) &&
		(Data.Size == 2u) && (Data.Data[0] == 1u) &&
		(Data.Data[1] == 2u)
	) {
		iResult = 0;
	}
	xrtValueRelease(pValue);
	pValue = xrtXlonParse(XRT_STR_LITERAL("currency(\"-0.0001\")"));
	if ( !pValue || !xrtValueGetCurrency(pValue, &Amount) || (Amount != -1) ) {
		iResult = 1;
	}
	xrtValueRelease(pValue);
	pValue = xrtXlonParse(XRT_STR_LITERAL("uint128(\"18446744073709551616\")"));
	if ( !xrtValueGetUInt128(pValue, &Wide) || (Wide.High != 1) || (Wide.Low != 0) ) iResult = 1;
	xrtValueRelease(pValue);
	return iResult;
}
