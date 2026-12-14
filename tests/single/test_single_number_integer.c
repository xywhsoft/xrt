#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#include <stdio.h>
#include <string.h>



/* 验证单头文件中的整数数值层。 */
int main(void)
{
	char sOutput[32];
	size_t iSize;
	uint64 iValue;

	if ( !xrtUIntWrite(UINT64_C(255), 16, sOutput, sizeof(sOutput),
			&iSize, (uint32)XNUMBER_PREFIX) ||
		 (strcmp(sOutput, "0xff") != 0) ||
		 !xrtUIntParse((xstrview){ sOutput, iSize }, 0,
			(uint32)XNUMBER_PARSE_PREFIX, &iValue) ||
		 (iValue != UINT64_C(255)) ) {
		return 1;
	}
	if ( xrtUIntParse((xstrview){ " 6", 2 }, 10, 0, &iValue) ||
		strcmp(xrtErrorMessage(xrtGetError()),
			"unexpected whitespace in integer text at byte 1 (0x20)") != 0 ) {
		return 2;
	}
	xrtClearError();
	if ( xrtUIntParse((xstrview){ " 6! ", 4 }, 10, XNUMBER_PARSE_SPACE, &iValue) ||
		strcmp(xrtErrorMessage(xrtGetError()),
			"unexpected character in integer text at byte 3 (0x21)") != 0 ) {
		return 3;
	}
	xrtClearError();
	printf("[PASS] single-number-integer\n");
	return 0;
}
