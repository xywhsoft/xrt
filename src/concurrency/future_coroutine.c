#include <xrt/detail/wait.h>
#include "../internal/xrt_future.h"
#include "../internal/xrt_coroutine.h"



#if defined(XRT_FEATURE_FUTURE_COROUTINE)

/* 挂起当前调度协程，直到 Future 完成、超时或协程取消。 */
XRT_API xwaitresult __xrtFutureAwaitUntil(xfuture* pFuture, double iDeadline)
{
    if ( !__xrtWaitValid(iDeadline) ) { return XWAIT_ERROR; }

	xrt_future_waiter tWaiter;
	xrt_co_wait tWait;
	xcoro* pCurrent;
	xwaitresult Result = XWAIT_OK;

	pFuture = xrtFutureRef(pFuture);
	if ( pFuture == NULL ) {
		return XWAIT_ERROR;
	}
	pCurrent = xrtCoCurrent();
	if ( (pCurrent == NULL) || (pCurrent->Scheduler == NULL) ) {
		xrtFutureDestroy(pFuture);
		__xrtErrorSetInvalidState();
		return XWAIT_ERROR;
	}
	if ( xrtFutureDone(pFuture) ) {
		xrtFutureDestroy(pFuture);
		return XWAIT_OK;
	}
	if ( !__xrtCoWaitOpen(pCurrent, &tWait) ) {
		xrtFutureDestroy(pFuture);
		return XWAIT_ERROR;
	}
	/* 轮询仍需处理取消和提前唤醒，但不会挂起，无需发布等待节点。 */
	if ( iDeadline != 0.0 ) {
		memset(&tWaiter, 0, sizeof(tWaiter));
		tWaiter.Proc = __xrtCoWaitWake;
		tWaiter.Data = &tWait;
		if ( !__xrtFutureWaiterAdd(pFuture, &tWaiter) ) {
			Result = XWAIT_ERROR;
			goto Close;
		}
	}
	while ( !xrtFutureDone(pFuture) ) {
		Result = __xrtCoWaitParkUntil(&tWait, iDeadline);
		if ( Result != XWAIT_OK ) {
			break;
		}
	}
	if ( iDeadline != 0.0 ) __xrtFutureWaiterRemove(pFuture, &tWaiter);
Close:
	__xrtCoWaitClose(&tWait);
	if ( xrtFutureDone(pFuture) ) {
		Result = XWAIT_OK;
	}
	xrtFutureDestroy(pFuture);
	return Result;
}



/* 永久挂起当前调度协程等待 Future。 */
XRT_API xwaitresult xrtFutureAwait(xfuture* pFuture)
{
	return __xrtFutureAwaitUntil(pFuture, INFINITY);
}



/* 在相对毫秒数内挂起当前调度协程等待 Future。 */
XRT_API xwaitresult xrtFutureAwaitFor(xfuture* pFuture, int64 iTimeout)
{
	return __xrtFutureAwaitUntil(pFuture, iTimeout == 0 ? 0.0 : __xrtWaitAfter(iTimeout));
}

#endif
