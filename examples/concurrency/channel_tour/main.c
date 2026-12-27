/* Channel 示范。只启用 CHANNEL 时演示缓冲、阻塞和超时。
 * 按需启用 CHANNEL_CANCEL、CHANNEL_SELECT、CHANNEL_COROUTINE。
 * 同时启用 THREAD 时，在独立线程上演示取消。
 */
#include <stdio.h>
#include <stdint.h>
#include <xrt.h>

#define EXAMPLE_TIMEOUT_MS	INT64_C(20)



#if defined(XRT_FEATURE_CHANNEL_CANCEL)
#if defined(XRT_FEATURE_THREAD)
/* 两个等待线程共用主线程创建的取消令牌。 */
typedef struct examplecancel {
	xchannel* pChannel;
	xcancel* pCancel;
	xwaitresult Result;
} examplecancel;

/* 发送端线程：满通道上 SendForCancel 挂起直到令牌触发。 */
static int32 exampleSendWaiter(ptr pArg)
{
	examplecancel* pJob = (examplecancel*)pArg;

	pJob->Result = xrtChannelSendForCancel(pJob->pChannel, (ptr)1,
		INT64_C(10000), pJob->pCancel);
	return 0;
}

/* 接收端线程：空通道上 RecvForCancel 挂起直到令牌触发。 */
static int32 exampleRecvWaiter(ptr pArg)
{
	examplecancel* pJob = (examplecancel*)pArg;
	ptr pItem = NULL;

	pJob->Result = xrtChannelRecvForCancel(pJob->pChannel, &pItem, INT64_C(10000), pJob->pCancel);
	return 0;
}

#endif

/* 通道已预先填满或清空，先后启动的线程都不能抢先提交。 */
static bool exampleCancel(xchannel* pFull, xchannel* pEmpty)
{
	xcancel* pCancel = xrtCancelCreate();
	ptr pItem = NULL;
	bool bOk;

	if ( !pCancel ) return false;
#if defined(XRT_FEATURE_THREAD)
	examplecancel SendJob = { pFull, pCancel, XWAIT_ERROR };
	examplecancel RecvJob = { pEmpty, pCancel, XWAIT_ERROR };
	xthread* pSend = xrtThreadCreate(exampleSendWaiter, &SendJob, 0u);
	xthread* pRecv = xrtThreadCreate(exampleRecvWaiter, &RecvJob, 0u);

	/* 取消既可先于等待，也可唤醒已挂起的线程。退出前必须等两端完成。 */
	bOk = xrtCancelRequest(pCancel);
	if ( pSend ) {
		bOk = xrtThreadWait(pSend) == XWAIT_OK && bOk;
		xrtThreadDestroy(pSend);
	}
	if ( pRecv ) {
		bOk = xrtThreadWait(pRecv) == XWAIT_OK && bOk;
		xrtThreadDestroy(pRecv);
	}
	bOk = bOk && SendJob.Result == XWAIT_CANCELLED && RecvJob.Result == XWAIT_CANCELLED;
#else
	bOk = xrtCancelRequest(pCancel);
#endif
	bOk = bOk && xrtChannelSendCancel(pFull, (ptr)9, pCancel) == XWAIT_CANCELLED &&
		xrtChannelRecvCancel(pEmpty, &pItem, pCancel) == XWAIT_CANCELLED &&
		xrtChannelSendForCancel(pFull, (ptr)9, 0, pCancel) == XWAIT_CANCELLED &&
		xrtChannelRecvForCancel(pEmpty, &pItem, 0, pCancel) == XWAIT_CANCELLED;
	xrtCancelDestroy(pCancel);
	return bOk;
}
#endif



#if defined(XRT_FEATURE_CHANNEL_SELECT)
/* 依次让发送、超时和接收成为唯一可选结果。 */
static bool exampleSelect(xchannel* pHeap, xchannel* pEmpty)
{
	ptr pItem = NULL;
	xchannelcase Cases[2];
	xchannelselectresult Select;

	Cases[0] = xrtChannelCaseSend(pHeap, (ptr)20);
	Cases[1] = xrtChannelCaseRecv(pEmpty, &pItem);
	Select = xrtChannelSelectTry(Cases, 2u);
	if ( Select.Wait != XWAIT_OK || Select.Index != 0u || Select.Result != XCHANNEL_OK ||
		 xrtChannelTrySend(pHeap, (ptr)21) != XCHANNEL_OK ) return false;
	Select = xrtChannelSelectFor(Cases, 2u, EXAMPLE_TIMEOUT_MS);
	if ( Select.Wait != XWAIT_TIMEOUT || xrtChannelTrySend(pEmpty, (ptr)30) != XCHANNEL_OK )
		return false;
	Select = xrtChannelSelectFor(Cases, 2u, INT64_C(1000));
	return Select.Wait == XWAIT_OK && Select.Index == 1u &&
		Select.Result == XCHANNEL_OK && pItem == (ptr)30;
}
#endif



#if defined(XRT_FEATURE_CHANNEL_COROUTINE)
/* 协程一：空通道 RecvAwaitFor 到期（返回 TIMEOUT）。 */
static ptr exampleCoRecvTimeout(ptr pData)
{
	xchannel* pChannel = (xchannel*)pData;
	ptr pItem = NULL;

	return (ptr)(uintptr_t)xrtChannelRecvAwaitFor(pChannel, &pItem,
		EXAMPLE_TIMEOUT_MS);
}

/* 协程二：满通道 SendAwaitFor 由接收协程唤醒。 */
static ptr exampleCoSendBlocked(ptr pData)
{
	xchannel* pChannel = (xchannel*)pData;

	return (ptr)(uintptr_t)xrtChannelSendAwaitFor(pChannel,
		(ptr)77, INT64_C(3000));
}

/* 协程三：SelectAwaitFor 在两条通道间选择（第二条预填）。 */
static ptr exampleCoSelect(ptr pData)
{
	xchannel* arrChannel = (xchannel*)pData;
	ptr pItem = NULL;
	xchannelcase Cases[2];
	xchannelselectresult Result;

	Cases[0] = xrtChannelCaseRecv(&arrChannel[0], &pItem);
	Cases[1] = xrtChannelCaseRecv(&arrChannel[1], &pItem);
	Result = xrtChannelSelectAwaitFor(Cases, 2u, INT64_C(3000));
	if ( Result.Wait == XWAIT_OK && Result.Result == XCHANNEL_OK ) {
		return pItem == (ptr)60 ? (ptr)(uintptr_t)(0x10 + Result.Index) : NULL;
	}
	return (ptr)(uintptr_t)Result.Wait;
}

/* 协程四：满通道 SendAwaitFor 到期（TIMEOUT）。 */
static ptr exampleCoSendTimeout(ptr pData)
{
	xchannel* pChannel = (xchannel*)pData;

	return (ptr)(uintptr_t)xrtChannelSendAwaitFor(pChannel, (ptr)1,
		EXAMPLE_TIMEOUT_MS);
}

/* 协程五：短时 RecvAwaitFor 到期返回 TIMEOUT。 */
static ptr exampleCoRecvExpired(ptr pData)
{
	xchannel* pChannel = (xchannel*)pData;
	ptr pItem = NULL;

	return (ptr)(uintptr_t)xrtChannelRecvAwaitFor(pChannel, &pItem, INT64_C(1));
}

/* 协程六只在首轮结束后启动，SelectAwait 可以立即取出 77。 */
static ptr exampleCoSelectForever(ptr pData)
{
	xchannel* arrChannel = (xchannel*)pData;
	ptr pItem = NULL;
	xchannelcase Cases[2];
	xchannelselectresult Result;

	Cases[0] = xrtChannelCaseRecv(&arrChannel[0], &pItem);
	Cases[1] = xrtChannelCaseRecv(&arrChannel[1], &pItem);
	Result = xrtChannelSelectAwait(Cases, 2u);
	if ( Result.Wait == XWAIT_OK && Result.Result == XCHANNEL_OK ) {
		return pItem == (ptr)77 ? (ptr)(uintptr_t)(0x20 + Result.Index) : NULL;
	}
	return (ptr)(uintptr_t)Result.Wait;
}

/* 协程七：SelectAwaitFor 到期（专用空通道，无 case 就绪）。 */
static ptr exampleCoSelectExpired(ptr pData)
{
	xchannel* pEmpty = (xchannel*)pData;
	ptr pItem = NULL;
	xchannelcase Cases[2];
	xchannelselectresult Result;

	Cases[0] = xrtChannelCaseRecv(pEmpty, &pItem);
	Cases[1] = xrtChannelCaseSend(pEmpty, (ptr)1);
	Result = xrtChannelSelectAwaitFor(Cases, 2u, INT64_C(1));
	return (ptr)(uintptr_t)Result.Wait;
}

/* 首轮 Select 取走 60，阻塞发送得以写入 77。第二轮再取出 77。 */
static bool exampleCoroutines(void)
{
	xchannel Channels[5];
	const size_t Capacity[] = { 1u, 1u, 1u, 0u, 0u };
	const xcoroproc Proc[] = { exampleCoRecvTimeout, exampleCoSendBlocked,
		exampleCoSelect, exampleCoSendTimeout, exampleCoRecvExpired,
		exampleCoSelectForever, exampleCoSelectExpired };
	ptr Data[] = { &Channels[1], Channels, Channels, &Channels[2],
		&Channels[3], Channels, &Channels[4] };
	const uintptr_t Expected[] = { XWAIT_TIMEOUT, XWAIT_OK, 0x10, XWAIT_TIMEOUT,
		XWAIT_TIMEOUT, 0x20, XWAIT_TIMEOUT };
	xcoro* Jobs[7] = { NULL };
	xcosched* pSched = NULL;
	size_t n = 0;
	bool bOk = false;

	for ( ; n < 5; ++n ) {
		if ( !xrtChannelInit(&Channels[n], Capacity[n]) ) goto Cleanup;
	}
	if ( xrtChannelTrySend(Channels, (ptr)60) != XCHANNEL_OK ||
		 xrtChannelTrySend(&Channels[2], (ptr)99) != XCHANNEL_OK ) goto Cleanup;
	pSched = xrtCoSchedCreate();
	if ( !pSched ) goto Cleanup;
	for ( size_t i = 0; i < 7; ++i ) {
		if ( i == 5 && (!xrtCoSchedRun(pSched) || xrtChannelCount(Channels) != 1u) )
			goto Cleanup;
		Jobs[i] = xrtCoSpawn(pSched, Proc[i], Data[i], NULL);
		if ( !Jobs[i] ) goto Cleanup;
	}
	if ( !xrtCoSchedRun(pSched) ) goto Cleanup;
	for ( size_t i = 0; i < 7; ++i ) {
		if ( (uintptr_t)xrtCoResult(Jobs[i]) != Expected[i] ) goto Cleanup;
	}
	bOk = true;

Cleanup:
	if ( pSched ) {
		if ( xrtCoSchedAlive(pSched) ) {
			(void)xrtCoSchedClose(pSched);
			(void)xrtCoSchedRun(pSched);
		}
		for ( size_t i = 0; i < 7; ++i ) bOk = xrtCoDestroy(Jobs[i]) && bOk;
		bOk = xrtCoSchedDestroy(pSched) && bOk;
		bOk = xrtCoThreadDetach() && bOk;
	}
	while ( n ) bOk = xrtChannelUnit(&Channels[--n]) && bOk;
	return bOk;
}
#endif



/* 在外部指针环上演示收发、关闭和重用。 */
static bool exampleBuffer(void)
{
	xchannel tEmbedded;
	ptr arrSlots[2];
	ptr pItem = NULL;
	bool bOk;

	if ( !xrtChannelInitBuffer(&tEmbedded, arrSlots, 2u) ) return false;
	bOk = xrtChannelCapacity(&tEmbedded) == 2u &&
		xrtChannelTrySend(&tEmbedded, (ptr)5) == XCHANNEL_OK &&
		xrtChannelCount(&tEmbedded) == 1u &&
		xrtChannelTryRecv(&tEmbedded, &pItem) == XCHANNEL_OK && pItem == (ptr)5;
	xrtChannelClose(&tEmbedded);
	bOk = bOk && xrtChannelIsClosed(&tEmbedded) && xrtChannelIsDrained(&tEmbedded) &&
		xrtChannelReset(&tEmbedded) && !xrtChannelIsClosed(&tEmbedded);
	return xrtChannelUnit(&tEmbedded) && bOk;
}



int main(void)
{
	xchannel* pHeap;
	xchannel* pEmpty;
	ptr pItem = NULL;
	int iResult = 1;

	if ( !exampleBuffer() ) return 1;
	puts("channel: buffer count=1/2 recv=try-ok reset=ok");
	pHeap = xrtChannelCreate(2u);
	pEmpty = xrtChannelCreate(1u);
	if ( !pHeap || !pEmpty ||
		 xrtChannelSend(pHeap, (ptr)1) != XWAIT_OK ||
		 xrtChannelSendFor(pHeap, (ptr)2, EXAMPLE_TIMEOUT_MS) != XWAIT_OK ||
		 xrtChannelSendFor(pHeap, (ptr)4, EXAMPLE_TIMEOUT_MS) != XWAIT_TIMEOUT ||
		 xrtChannelRecvFor(pEmpty, &pItem, EXAMPLE_TIMEOUT_MS) != XWAIT_TIMEOUT ||
		 pItem != NULL ) goto Cleanup;
	puts("channel: send/recv timeout ok");

#if defined(XRT_FEATURE_CHANNEL_CANCEL)
	if ( !exampleCancel(pHeap, pEmpty) ) goto Cleanup;
	puts("channel: cancel send/recv ok");
#endif
	if ( xrtChannelRecv(pHeap, &pItem) != XWAIT_OK || pItem != (ptr)1 ||
		 xrtChannelRecvFor(pHeap, &pItem, 0) != XWAIT_OK || pItem != (ptr)2 ) goto Cleanup;
#if defined(XRT_FEATURE_CHANNEL_SELECT)
	if ( !exampleSelect(pHeap, pEmpty) ) goto Cleanup;
	puts("channel: select send/timeout/recv ok");
#endif
#if defined(XRT_FEATURE_CHANNEL_COROUTINE)
	if ( !exampleCoroutines() ) goto Cleanup;
	puts("channel: 7 coroutines ok");
#endif
	iResult = 0;

Cleanup:
	if ( !xrtChannelDestroy(pHeap) ) iResult = 1;
	if ( !xrtChannelDestroy(pEmpty) ) iResult = 1;
	return iResult;
}
