#define XRT_MODULE_NUMBER_FORMAT_INTEGER
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#if defined(XRT_FEATURE_NUMBER_FORMAT_FLOAT) || defined(XRT_FEATURE_NUMBER_FLOAT)
#error "Integer presentation formatting must not enable floating-point text"
#endif

int main(void)
{
	size_t iSize;
	str sText = xrtIntFormatSized(INT64_MIN, XRT_STR_LITERAL(",d"), &iSize);
	if ( sText == NULL || iSize != 26 ||
		 strcmp(sText, "-9,223,372,036,854,775,808") != 0 ) {
		return 1;
	}
	xrtFree(sText);
	sText = xrtUIntFormatSized(0, XRT_STR_LITERAL("4c"), &iSize);
	if ( sText == NULL || iSize != 4 || memcmp(sText, "   \0", 5) != 0 ) {
		return 2;
	}
	xrtFree(sText);
	return 0;
}
