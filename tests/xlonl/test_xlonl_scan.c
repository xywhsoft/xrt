#include "../test.h"
#include "../../src/internal/xrt_xlonl.h"

static xtextlinesrecordresult validateRecord(
	xstrview Record, const void* pConfig, xtextvaluebudget* pBudget, ptr pState
)
{
	(void)pState;
	return __xrtXlonValidateBudget(Record, (const xxlonreadconfig*)pConfig, pBudget)
		? XTEXT_LINES_RECORD_OK : XTEXT_LINES_RECORD_INVALID;
}

int main(void)
{
	xstrview Text = XRT_STR_LITERAL("bytes(\"AQID\")\r\n\r\nbytes(\"BAUG\")");
	testRequire(xrtXlonlValid(Text), "XLONL scanner rejected two valid byte records");

	xxlonreadconfig Record;
	xrtXlonReadConfigInit(&Record);
	xtextlinesreadconfig Lines = {
		.MaxInputBytes = Text.Size, .MaxLineBytes = Text.Size,
		.MaxRecords = 2, .MaxTotalValues = 2, .MaxTotalDecodedBytes = 6, .Record = &Record
	};
	testRequire(__xrtTextLinesValidate(Text, &Lines, &__xrtXlonlFormat, validateRecord),
		"exact aggregate budget rejected");
	Lines.MaxTotalDecodedBytes = 5;
	testRequire(!__xrtTextLinesValidate(Text, &Lines, &__xrtXlonlFormat, validateRecord),
		"decoded byte budget did not carry across records");
	const xerror* pError = xrtGetError();
	const xerror* pCause = xrtErrorCause(pError);
	xxlonllocation Location;
	testRequire(pError != NULL && xrtErrorCode(pError) == XXLONL_ERROR_LIMIT &&
		pCause != NULL && xrtErrorKind(pCause) == XERR_RANGE && xrtErrorCode(pCause) == XXLON_ERROR_LIMIT &&
		xrtXlonlErrorLocation(pError, &Location) && Location.Line == 3 && Location.RecordIndex == 1,
		"aggregate limit lost its cause or record location");
	xrtClearError();
	return 0;
}
