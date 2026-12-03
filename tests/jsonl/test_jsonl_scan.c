#include "../test.h"

int main(void)
{
	xrtSetErrorKind(XERR_CANCELLED);
	const xerror* pPrior = xrtGetError();
	testRequire(pPrior != NULL, "ambient error setup failed");
	testRequire(xrtJsonlValid(XRT_STR_LITERAL("\n\r\n\t \r\n[1]\r\n{\"x\":1,\"x\":2}")),
		"JSONL validation rejected valid records");
	testRequire(xrtGetError() == pPrior, "successful validation changed the ambient error");
	xrtClearError();
	testRequire(xrtJsonlValid((xstrview){ NULL, 0 }), "empty view rejected");
	testRequire(!xrtJsonlValid((xstrview){ NULL, 1 }), "invalid view accepted");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_ARGUMENT, "invalid view error kind");
	xrtClearError();

	testRequire(!xrtJsonlValid(XRT_STR_LITERAL("{}\r\n\r\n  ?\n")), "bad record accepted");
	const xerror* pError = xrtGetError();
	xjsonllocation Location;
	testRequire(pError != NULL && xrtJsonlErrorLocation(pError, &Location), "record location missing");
	testRequire(Location.Offset == 8 && Location.Line == 3 && Location.Column == 3 &&
		Location.RecordIndex == 1, "record location mismatch");
	const xerror* pCause = xrtErrorCause(pError);
	testRequire(xrtErrorCode(pError) == XJSONL_ERROR_RECORD && pCause != NULL &&
		xrtErrorCode(pCause) == XJSON_ERROR_SYNTAX, "record error chain mismatch");
	xrtClearError();
	return 0;
}
