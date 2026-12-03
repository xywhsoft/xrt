#define XRT_MODULE_NUMBER_FORMAT_FLOAT
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#if defined(XRT_FEATURE_NUMBER_FORMAT_INTEGER) || defined(XRT_FEATURE_NUMBER_INTEGER) || \
	defined(XRT_FEATURE_UNICODE)
#error "Floating-point presentation formatting must not enable integer text or Unicode"
#endif

int main(void)
{
	size_t iSize;
	str sText = xrtNumFormatSized(0.125, XRT_STR_LITERAL(".1%"), &iSize);
	if ( sText == NULL || iSize != 5 || strcmp(sText, "12.5%") != 0 ) {
		return 1;
	}
	xrtFree(sText);
	return 0;
}
