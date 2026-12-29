#include <xrt/detail/wait.h>
#include "../internal/xrt_channel.h"
#include "../internal/xrt_coroutine.h"



#if defined(XRT_FEATURE_CHANNEL_COROUTINE)

/* 把 Channel 操作结果映射为统一等待结果。 */
static xwaitresult __xrtChannelAwaitResult(
	xchannelselectresult tResult
)
{
	if ( tResult.Wait != XWAIT_OK ) {
		return tResult.Wait;
	}
	if ( tResult.Result == XCHANNEL_OK ) {
		return XWAIT_OK;
	}
	if ( tResult.Result == XCHANNEL_CLOSED ) {
		return XWAIT_CLOSED;
	}
	return XWAIT_ERROR;
}



/* 只有需要挂起才申请令牌，后续重检复用同一代际。 */
static bool __xrtChannelAwaitPrepare(ptr pData)
{
	xrt_co_wait* pWait = (xrt_co_wait*)pData;

	return pWait->Token != 0 || __xrtCoWaitOpen(pWait->Coroutine, pWait);
}



/* 注册 case 后当前协程会主动重检，只有其他执行上下文才需要投递。 */
static void __xrtChannelAwaitWake(ptr pData)
{
	xrt_co_wait* pWait = (xrt_co_wait*)pData;

	if ( xrtCoCurrent() != pWait->Coroutine ) __xrtCoWaitWake(pWait);
}



/* 在当前协程中执行一次多路 Channel 等待。 */
XRT_API xchannelselectresult __xrtChannelSelectAwaitUntil(
	const xchannelcase* pCases,
	size_t iCount,
	double iDeadline
)
{
	xchannelselectresult tResult;
	xrt_co_wait tWait;

	if ( !__xrtWaitValid(iDeadline) || !(tWait.Coroutine = __xrtCoWaitCurrent()) ) {
		return (xchannelselectresult){XWAIT_ERROR, XCHANNEL_SELECT_NONE, XCHANNEL_ERROR};
	}
	tWait.Token = 0;
	tResult = __xrtChannelSelectWait(
		pCases,
		iCount,
		iDeadline,
		NULL,
		__xrtChannelAwaitWake,
		__xrtChannelAwaitPrepare,
		__xrtCoWaitParkUntil,
		&tWait
	);
	if ( tWait.Token ) __xrtCoWaitClose(&tWait);
	return tResult;
}



/* 在当前协程中无限期等待任意一个 case。 */
XRT_API xchannelselectresult xrtChannelSelectAwait(
	const xchannelcase* pCases,
	size_t iCount
)
{
	return __xrtChannelSelectAwaitUntil(
		pCases,
		iCount,
		INFINITY
	);
}



/* 在当前协程中等待任意 case 到相对期限。 */
XRT_API xchannelselectresult xrtChannelSelectAwaitFor(
	const xchannelcase* pCases,
	size_t iCount,
	int64 iTimeout
)
{
	return __xrtChannelSelectAwaitUntil(
		pCases,
		iCount,
		iTimeout == 0 ? 0.0 : __xrtWaitAfter(iTimeout)
	);
}



/* 在当前协程中发送一个可为空的指针值。 */
XRT_API xwaitresult __xrtChannelSendAwaitUntil(
	xchannel* pChannel,
	ptr pItem,
	double iDeadline
)
{

	xchannelcase tCase = xrtChannelCaseSend(pChannel, pItem);

	return __xrtChannelAwaitResult(
		__xrtChannelSelectAwaitUntil(&tCase, 1, iDeadline)
	);
}



/* 在当前协程中无限期发送一个指针值。 */
XRT_API xwaitresult xrtChannelSendAwait(
	xchannel* pChannel,
	ptr pItem
)
{
	return __xrtChannelSendAwaitUntil(
		pChannel,
		pItem,
		INFINITY
	);
}



/* 在当前协程中发送一个指针值到相对期限。 */
XRT_API xwaitresult xrtChannelSendAwaitFor(
	xchannel* pChannel,
	ptr pItem,
	int64 iTimeout
)
{
	return __xrtChannelSendAwaitUntil(
		pChannel,
		pItem,
		iTimeout == 0 ? 0.0 : __xrtWaitAfter(iTimeout)
	);
}



/* 在当前协程中接收一个可为空的指针值。 */
XRT_API xwaitresult __xrtChannelRecvAwaitUntil(
	xchannel* pChannel,
	ptr* pItem,
	double iDeadline
)
{

	xchannelcase tCase = xrtChannelCaseRecv(pChannel, pItem);

	return __xrtChannelAwaitResult(
		__xrtChannelSelectAwaitUntil(&tCase, 1, iDeadline)
	);
}



/* 在当前协程中无限期接收一个指针值。 */
XRT_API xwaitresult xrtChannelRecvAwait(
	xchannel* pChannel,
	ptr* pItem
)
{
	return __xrtChannelRecvAwaitUntil(
		pChannel,
		pItem,
		INFINITY
	);
}



/* 在当前协程中接收一个指针值到相对期限。 */
XRT_API xwaitresult xrtChannelRecvAwaitFor(
	xchannel* pChannel,
	ptr* pItem,
	int64 iTimeout
)
{
	return __xrtChannelRecvAwaitUntil(
		pChannel,
		pItem,
		iTimeout == 0 ? 0.0 : __xrtWaitAfter(iTimeout)
	);
}

#endif
