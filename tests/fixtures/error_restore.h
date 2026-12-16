#ifndef XRT_TEST_ERROR_RESTORE_H
#define XRT_TEST_ERROR_RESTORE_H

#include "../test.h"

/* 允许操作自身产生新错误，只拒绝再次通知同一个历史错误。 */
static void testRejectReplay(const xerror* pError, ptr pPrevious)
{
	testRequire(pError != pPrevious, "previous error notified twice");
}

static xerror* testErrorRestoreBegin(void)
{
	xrtSetErrorInfo(XERR_STATE, "test.restore", 1, "previous error");
	xerror* pPrevious = xrtErrorRef(xrtGetError());
	testRequire(pPrevious != NULL, "create previous error");
	xrtSetErrorHandler(testRejectReplay, pPrevious);
	return pPrevious;
}

static void testErrorRestoreEnd(xerror* pPrevious)
{
	xrtSetErrorHandler(NULL, NULL);
	testRequire(xrtGetError() == pPrevious, "previous error not restored");
	xrtErrorFree(pPrevious);
	xrtClearError();
}

#endif
