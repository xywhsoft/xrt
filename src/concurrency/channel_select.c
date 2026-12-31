#include <xrt/detail/wait.h>
#include "../internal/xrt_channel.h"



#if defined(XRT_INTERNAL_CHANNEL_WAIT)

/* 全局轮转票据避免固定从第一个 case 开始造成长期偏置。 */
static xatomic32 __xrtChannelSelectTicket = XRT_ATOMIC32_INIT(0);

size_t __xrtChannelSelectStartIndex(size_t iCount)
{
	return iCount==1u ? 0 : xrtAtomic32FetchAdd(
		&__xrtChannelSelectTicket,1u,XMEMORY_RELAXED)%iCount;
}

static void __xrtChannelSelectNotifyLocked(xrt_channel_impl* pImpl,
	xrt_channel_select_state* pSelect)
{
	#if defined(XRT_FEATURE_CHANNEL_SUBSCRIBE)
		if(pSelect->Deferred) {
			__xrtChannelSubscriptionWakeLocked(pImpl,pSelect->Deferred);
			return;
		}
	#else
		(void)pImpl;
	#endif
	pSelect->Wake(pSelect->WakeData);
}

/* A rendezvous candidate whose state was temporarily CLAIMING becomes
 * eligible again on abort. Wake only opposite, different selections; waking
 * self/same-operation idle cases would turn an empty wait into a busy loop. */
static void __xrtChannelSelectNotifyPeersLocked(xrt_channel_impl* pImpl,
	const xrt_channel_select_waiter* pChanged)
{
	xrt_channel_select_waiter* pOther=pChanged->Operation==XCHANNEL_OP_RECV ?
		pImpl->SelectSendWaiters : pImpl->SelectWaiters;
	xrt_channel_select_waiter* pFirst=pOther;
	if(!pOther || pOther->Operation==pChanged->Operation) return;
	do {
		if(pOther->Select!=pChanged->Select)
			__xrtChannelSelectNotifyLocked(pImpl,pOther->Select);
		pOther=pOther->Next;
	} while(pOther!=pFirst && pOther->Operation!=pChanged->Operation);
}



/* 构造一个没有 case 被选中的结果。 */
static xchannelselectresult __xrtChannelSelectEmpty(xwaitresult iWait)
{
	xchannelselectresult tResult;

	tResult.Wait = iWait;
	tResult.Index = XCHANNEL_SELECT_NONE;
	tResult.Result = XCHANNEL_ERROR;
	return tResult;
}



/* 构造一个已经选择具体 case 的结果。 */
static xchannelselectresult __xrtChannelSelectChosen(
	size_t iIndex,
	xchannelresult iResult
)
{
	xchannelselectresult tResult;

	tResult.Wait = iResult == XCHANNEL_ERROR ?
		XWAIT_ERROR : XWAIT_OK;
	tResult.Index = iIndex;
	tResult.Result = iResult;
	return tResult;
}



/* 读取一次 Select 的原子赢家。 */
static uint32 __xrtChannelSelectWinner(
	const xrt_channel_select_state* pSelect
)
{
	return xrtAtomic32Load(
		&pSelect->Winner,
		XMEMORY_ACQUIRE
	);
}



/* 把未提交的 Select 固定为超时、取消或平台错误。 */
bool __xrtChannelSelectStop(
	xrt_channel_select_state* pSelect,
	xwaitresult iResult
)
{
	uint32 iExpected = XRT_CHANNEL_SELECT_NONE;

	if (
		!xrtAtomic32CompareExchange(
			&pSelect->Winner,
			&iExpected,
			XRT_CHANNEL_SELECT_CLAIMING,
			XMEMORY_ACQ_REL,
			XMEMORY_ACQUIRE
		)
	) {
		return false;
	}
	pSelect->StopResult = iResult;
	xrtAtomic32Store(
		&pSelect->Winner,
		XRT_CHANNEL_SELECT_STOPPED,
		XMEMORY_RELEASE
	);
	pSelect->Wake(pSelect->WakeData);
	return true;
}



/* 检查取消和截止时间，但不覆盖已经提交的 case。 */
static xwaitresult __xrtChannelSelectStopReason(
	double iDeadline,
	ptr pCancel
)
{
	#if defined(XRT_FEATURE_CHANNEL_SELECT_CANCEL)
		if (
			(pCancel != NULL) &&
			xrtCancelRequested((xcancel*)pCancel)
		) {
			return XWAIT_CANCELLED;
		}
	#else
		(void)pCancel;
	#endif
	return __xrtWaitExpired(iDeadline) ?
		XWAIT_TIMEOUT : XWAIT_OK;
}



/* 输出可能嵌在同一结构体数组中。地址差的最大公约数给出所有输出共有的步长，
 * case 可乱序、重复或穿插发送。步长小于等于指针大小时没有可跳过的空隙。 */
static uintptr_t __xrtChannelSelectStride(
	const xchannelcase* pCases, size_t iCount, uintptr_t iFirst, uintptr_t iLimit
)
{
	uintptr_t iStride = iLimit - iFirst - sizeof(ptr);

	for ( size_t j = 0; j < iCount && iStride > sizeof(ptr); j++ ) {
		if ( pCases[j].Operation != XCHANNEL_OP_RECV ) continue;
		uintptr_t iDelta = (uintptr_t)pCases[j].Output - iFirst;
		while ( iDelta ) {
			uintptr_t iRest = iStride % iDelta;
			iStride = iDelta;
			iDelta = iRest;
		}
	}
	return iStride;
}



/* 仅当整个区间落在两个可能的输出之间或总范围外时才跳过精查。 */
static inline bool __xrtChannelSelectInGap(
	uintptr_t iBase, size_t iBytes, uintptr_t iFirst, uintptr_t iLimit, uintptr_t iStride
)
{
	if ( iBase >= iLimit || iBase + iBytes <= iFirst ) return true;
	if ( iBase < iFirst || iBytes >= iStride ) return false;
	uintptr_t iOffset = (iBase - iFirst) % iStride;
	return iOffset >= sizeof(ptr) && iBytes <= iStride - iOffset;
}



/* 检查全部 case 和跨 Channel 别名，最后校验轮转起点以复用它的锁。 */
static bool __xrtChannelSelectValidate(
	const xchannelcase* pCases,
	size_t iCount,
	size_t* pStart,
	xrt_channel_impl** ppFirst
)
{
	size_t iCaseBytes, i;
	uintptr_t iCases = (uintptr_t)pCases;
	uintptr_t iFirst = UINTPTR_MAX, iLimit = 0, iStride = 0;

	if (
		(pCases == NULL) ||
		(iCount == 0) ||
		(iCount > ((size_t)XRT_CHANNEL_SELECT_MAX_INDEX + 1u)) ||
		((iCases & (sizeof(ptr) - 1u)) != 0) ||
		(iCount > (SIZE_MAX / sizeof(xchannelcase)))
	) goto invalid;
	iCaseBytes = iCount * sizeof(xchannelcase);
	if ( iCases > UINTPTR_MAX - iCaseBytes ) goto invalid;

	/* 输出、描述符和消息环均按指针大小对齐，检查输出起点即可判断是否重叠。 */
	for ( i = 0; i < iCount; i++ ) {
		const xchannelcase* pCase = &pCases[i];
		uintptr_t iChannel = (uintptr_t)pCase->Channel;
		uintptr_t iOutput;

		if ( !iChannel ||
			(pCase->Operation != XCHANNEL_OP_RECV && pCase->Operation != XCHANNEL_OP_SEND) ||
			(iChannel < iCases + iCaseBytes && iChannel + sizeof(xchannel) > iCases) ) goto invalid;
		if ( pCase->Operation == XCHANNEL_OP_SEND ) continue;
		iOutput = (uintptr_t)pCase->Output;
		if ( !iOutput ||
			(iOutput & (sizeof(ptr) - 1u)) != 0 ||
			iOutput > UINTPTR_MAX - sizeof(ptr) ||
			iOutput - iCases < iCaseBytes ) goto invalid;
		if ( iOutput < iFirst ) iFirst = iOutput;
		if ( iOutput + sizeof(ptr) > iLimit ) iLimit = iOutput + sizeof(ptr);
	}

	/* 从起点的前一项倒序检查。始终只持有一个锁，分散的输出仍在锁外复核。 */
	if ( iCount == 2u && iLimit ) iStride = iLimit - iFirst - sizeof(ptr);
	*pStart = __xrtChannelSelectStartIndex(iCount);
	i = *pStart;
	for ( size_t n = iCount; n; --n ) {
		if ( !i ) i = iCount;
		xchannel* pChannel = pCases[--i].Channel;
		xrt_channel_impl* pImpl;
		uintptr_t iChannel = (uintptr_t)pChannel;
		uintptr_t iItems;
		size_t iItemBytes;

		if ( n > 1 && pChannel == pCases[i ? i - 1u : iCount - 1u].Channel ) continue;
		pImpl = __xrtChannelLock(pChannel);
		if ( !pImpl ) return false;
		iItems = (uintptr_t)pImpl->Items;
		iItemBytes = pImpl->Capacity * sizeof(ptr);
		if ( iItems < iCases + iCaseBytes && iItems + iItemBytes > iCases ) {
			__xrtChannelUnlock(pImpl);
			goto invalid;
		}

		/* 对象、消息环和输出都已排除地址回绕。纯发送时 iLimit 为零。 */
		if ( __xrtChannelSelectInGap(iChannel, sizeof(xchannel), iFirst, iLimit, iStride) &&
			__xrtChannelSelectInGap(iItems, iItemBytes, iFirst, iLimit, iStride) ) {
			if ( n == 1u ) {
				*ppFirst = pImpl;
				return true;
			}
			__xrtChannelUnlock(pImpl);
			continue;
		}
		__xrtChannelUnlock(pImpl);
		/* 仅在后面还有通道要检查时，在锁外计算一次公共步长。 */
		if ( !iStride && n > 1 ) {
			iStride = __xrtChannelSelectStride(pCases, iCount, iFirst, iLimit);
		}
		for ( size_t j = 0; j < iCount; j++ ) {
			uintptr_t iOutput;

			if ( pCases[j].Operation != XCHANNEL_OP_RECV ) continue;
			iOutput = (uintptr_t)pCases[j].Output;
			if ( (iOutput < iChannel + sizeof(xchannel) && iOutput + sizeof(ptr) > iChannel) ||
				(iOutput - iItems < iItemBytes) ) goto invalid;
		}
	}
	return true;

invalid:
	__xrtErrorSetInvalidArgument();
	return false;
}



/* 尝试一个未注册 case，首项可复用校验时的锁。只写回选中的接收输出。 */
static xchannelresult __xrtChannelSelectTryCase(
	const xchannelcase* pCase,
	xrt_channel_impl* pImpl
)
{
	xchannelresult iResult;
	ptr pItem = NULL;

	if ( !pImpl ) {
		pImpl = __xrtChannelLock(pCase->Channel);
		if ( !pImpl ) return XCHANNEL_ERROR;
	}
	if ( pCase->Operation == XCHANNEL_OP_SEND ) {
		iResult = __xrtChannelTrySendLocked(
			pImpl,
			pCase->Value
		);
	} else {
		iResult = __xrtChannelTryRecvLocked(pImpl, &pItem);
		if (
			(iResult == XCHANNEL_OK) ||
			(iResult == XCHANNEL_CLOSED)
		) {
			*pCase->Output = pItem;
		}
	}
	__xrtChannelUnlock(pImpl);
	return iResult;
}



/* 按轮转起点尝试全部未注册 case。 */
static xchannelselectresult __xrtChannelSelectTryCases(
	const xchannelcase* pCases,
	size_t iCount,
	size_t* pStart
)
{
	xrt_channel_impl* pFirst = NULL;

	if ( !__xrtChannelSelectValidate(pCases, iCount, pStart, &pFirst) ) {
		return __xrtChannelSelectEmpty(XWAIT_ERROR);
	}
	for ( size_t i = 0; i < iCount; i++ ) {
		size_t iIndex = *pStart + i;
		xchannelresult iResult;

		if ( iIndex >= iCount ) {
			iIndex -= iCount;
		}
		iResult = __xrtChannelSelectTryCase(&pCases[iIndex], i ? NULL : pFirst);
		if (
			(iResult != XCHANNEL_EMPTY) &&
			(iResult != XCHANNEL_FULL)
		) {
			return __xrtChannelSelectChosen(iIndex, iResult);
		}
	}
	return __xrtChannelSelectEmpty(XWAIT_TIMEOUT);
}



/* 把一个等待节点追加到 Channel，保持同类选择者的注册顺序。 */
bool __xrtChannelSelectRegister(
	xrt_channel_select_waiter* pWaiter
)
{
	xrt_channel_impl* pImpl = __xrtChannelLock(pWaiter->Channel);
	xrt_channel_select_waiter* pBefore;

	if ( pImpl == NULL ) {
		return false;
	}
	if ( pImpl->SelectWaiters == NULL ) {
		pWaiter->Next = pWaiter;
		pWaiter->Previous = pWaiter;
		pImpl->SelectWaiters = pWaiter;
	} else {
		pBefore = pWaiter->Operation == XCHANNEL_OP_RECV && pImpl->SelectSendWaiters ?
			pImpl->SelectSendWaiters : pImpl->SelectWaiters;
		pWaiter->Next = pBefore;
		pWaiter->Previous = pBefore->Previous;
		pBefore->Previous->Next = pWaiter;
		pBefore->Previous = pWaiter;
		if ( pWaiter->Operation == XCHANNEL_OP_RECV &&
			pImpl->SelectWaiters == pImpl->SelectSendWaiters )
			pImpl->SelectWaiters = pWaiter;
	}
	if ( pWaiter->Operation == XCHANNEL_OP_SEND && !pImpl->SelectSendWaiters )
		pImpl->SelectSendWaiters = pWaiter;
	pWaiter->Registered = true;

	/* Registration changes no buffered readiness. Only the opposite rendezvous
	 * segment can gain a peer: never rescan/wake N same-direction idle cases. */
	if ( pImpl->Capacity == 0 ) {
		__xrtChannelSelectNotifyPeersLocked(pImpl,pWaiter);
	}
	__xrtChannelUnlock(pImpl);
	return true;
}



/* 从 Channel 等待链移除一个已经注册的节点。 */
static void __xrtChannelSelectUnregister(
	xrt_channel_select_waiter* pWaiter
)
{
	xrt_channel_impl* pImpl;

	if ( !pWaiter->Registered ) {
		return;
	}
	pImpl = __xrtChannelLock(pWaiter->Channel);
	if ( pImpl == NULL ) {
		return;
	}
	if ( pWaiter->Next == pWaiter ) {
		pImpl->SelectWaiters = NULL;
		pImpl->SelectSendWaiters = NULL;
	} else {
		if ( pImpl->SelectWaiters == pWaiter ) pImpl->SelectWaiters = pWaiter->Next;
		if ( pImpl->SelectSendWaiters == pWaiter )
			pImpl->SelectSendWaiters = pWaiter->Next->Operation == XCHANNEL_OP_SEND ?
				pWaiter->Next : NULL;
		pWaiter->Previous->Next = pWaiter->Next;
		pWaiter->Next->Previous = pWaiter->Previous;
	}
	pWaiter->Next = NULL;
	pWaiter->Previous = NULL;
	pWaiter->Registered = false;
	/* Removing an unavailable/terminal case cannot create readiness. A committed
	 * transfer already delivered its state-change notification under the lock. */
	__xrtChannelUnlock(pImpl);
}



/* 依次移除当前 Select 已经注册的全部节点。 */
void __xrtChannelSelectUnregisterAll(
	xrt_channel_select_waiter* pWaiters,
	size_t iCount
)
{
	for ( size_t i = 0; i < iCount; i++ ) {
		__xrtChannelSelectUnregister(&pWaiters[i]);
	}
}



/* 在 Channel 锁内尝试提交一个已注册 case。 */
static void __xrtChannelSelectTryWaiter(
	xrt_channel_select_waiter* pWaiter
)
{
	xrt_channel_impl* pImpl;
	xchannelresult iResult;
	ptr pItem = NULL;

	if ( !pWaiter->Registered ) {
		return;
	}
	pImpl = __xrtChannelLock(pWaiter->Channel);
	if ( pImpl == NULL ) {
		return;
	}
	if ( !__xrtChannelSelectClaim(pWaiter) ) {
		__xrtChannelUnlock(pImpl);
		return;
	}

	if ( pWaiter->Operation == XCHANNEL_OP_SEND ) {
		iResult = __xrtChannelTrySendLocked(
			pImpl,
			pWaiter->Value
		);
	} else {
		iResult = __xrtChannelTryRecvLocked(pImpl, &pItem);
	}
	if (
		(iResult == XCHANNEL_EMPTY) ||
		(iResult == XCHANNEL_FULL)
	) {
		__xrtChannelSelectAbort(pWaiter);
		__xrtChannelUnlock(pImpl);
		return;
	}

	if (
		(pWaiter->Operation == XCHANNEL_OP_RECV) &&
		(
			(iResult == XCHANNEL_OK) ||
			(iResult == XCHANNEL_CLOSED)
		)
	) {
		*pWaiter->Output = pItem;
	}
	__xrtChannelSelectCommit(pWaiter, iResult);
	__xrtChannelUnlock(pImpl);
}



/* 按轮转起点尝试全部已注册 case。 */
void __xrtChannelSelectTryWaiters(
	xrt_channel_select_waiter* pWaiters,
	size_t iCount,
	size_t iStart
)
{
	for ( size_t i = 0; i < iCount; i++ ) {
		size_t iIndex = iStart + i;

		if (
			__xrtChannelSelectWinner(
				pWaiters[0].Select
			) != XRT_CHANNEL_SELECT_NONE
		) {
			return;
		}
		if ( iIndex >= iCount ) {
			iIndex -= iCount;
		}
		__xrtChannelSelectTryWaiter(&pWaiters[iIndex]);
	}
}



#if defined(XRT_FEATURE_CHANNEL_SELECT_CANCEL)

/* 取消回调只唤醒等待驱动，提交竞争仍由原子赢家决定。 */
static void __xrtChannelSelectCancelWake(ptr pData)
{
	xrt_channel_select_state* pSelect =
		(xrt_channel_select_state*)pData;

	if ( pSelect != NULL ) {
		pSelect->Wake(pSelect->WakeData);
	}
}

#endif



/* 用调用方等待驱动完成 Select 的注册、等待、停止和清理。 */
xchannelselectresult __xrtChannelSelectWait(
	const xchannelcase* pCases,
	size_t iCount,
	double iDeadline,
	ptr pCancel,
	xrt_channel_select_wake_proc pWake,
	xrt_channel_select_prepare_proc pPrepare,
	xrt_channel_select_wait_proc pWait,
	ptr pWaitData
)
{
	xchannelselectresult tTry;
	xrt_channel_select_waiter* pWaiters;
	xrt_channel_select_waiter arrInline[
		XRT_CHANNEL_SELECT_INLINE_CASES
	];
	xrt_channel_select_state tSelect;
	size_t iStart;
	uint32 iWinner;
	bool bAllocated;
	#if defined(XRT_FEATURE_CHANNEL_SELECT_CANCEL)
		xcancelwatch* pWatch = NULL;
	#endif

	if ( (pWake == NULL) || (pWait == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return __xrtChannelSelectEmpty(XWAIT_ERROR);
	}
	tTry = __xrtChannelSelectTryCases(pCases, iCount, &iStart);
	if ( tTry.Wait != XWAIT_TIMEOUT || (iDeadline == 0.0 && !pCancel) ) {
		return tTry;
	}
	tTry.Wait = __xrtChannelSelectStopReason(
		iDeadline,
		pCancel
	);
	if ( tTry.Wait != XWAIT_OK ) {
		return __xrtChannelSelectEmpty(tTry.Wait);
	}
	if (
		(pPrepare != NULL) &&
		!pPrepare(pWaitData)
	) {
		return __xrtChannelSelectEmpty(XWAIT_ERROR);
	}

	bAllocated = iCount > XRT_CHANNEL_SELECT_INLINE_CASES;
	if ( bAllocated ) {
		/* 交由分配器校验节点总字节数，避免窄平台乘法回绕。 */
		pWaiters = (xrt_channel_select_waiter*)xrtCalloc(iCount, sizeof(*pWaiters));
		if ( pWaiters == NULL ) {
			return __xrtChannelSelectEmpty(XWAIT_ERROR);
		}
	} else {
		pWaiters = arrInline;
		memset(pWaiters, 0, iCount * sizeof(*pWaiters));
	}
	memset(&tSelect, 0, sizeof(tSelect));
	xrtAtomic32Init(
		&tSelect.Winner,
		XRT_CHANNEL_SELECT_NONE
	);
	tSelect.Wake = pWake;
	tSelect.WakeData = pWaitData;
	tSelect.StopResult = XWAIT_ERROR;

	#if defined(XRT_FEATURE_CHANNEL_SELECT_CANCEL)
		if ( pCancel != NULL ) {
			pWatch = xrtCancelWatch(
				(xcancel*)pCancel,
				__xrtChannelSelectCancelWake,
				&tSelect
			);
			if ( pWatch == NULL ) {
				if ( bAllocated ) {
					xrtFree(pWaiters);
				}
				return __xrtChannelSelectEmpty(XWAIT_ERROR);
			}
		}
	#endif

	/* 节点完整初始化后再逐项发布到 Channel 等待链。 */
	for ( size_t i = 0; i < iCount; i++ ) {
		pWaiters[i].Select = &tSelect;
		pWaiters[i].Channel = pCases[i].Channel;
		pWaiters[i].Value = pCases[i].Value;
		pWaiters[i].Output = pCases[i].Output;
		pWaiters[i].Index = (uint32)i;
		pWaiters[i].Operation = pCases[i].Operation;
		pWaiters[i].Result = XCHANNEL_ERROR;
		if ( !__xrtChannelSelectRegister(&pWaiters[i]) ) {
			(void)__xrtChannelSelectStop(
				&tSelect,
				XWAIT_ERROR
			);
			break;
		}
		if (
			__xrtChannelSelectWinner(
				&tSelect
			) != XRT_CHANNEL_SELECT_NONE
		) {
			break;
		}
	}

	for ( ;; ) {
		xwaitresult iStop;
		xwaitresult iWait;

		iWinner = __xrtChannelSelectWinner(&tSelect);
		if (
			(iWinner != XRT_CHANNEL_SELECT_NONE) &&
			(iWinner != XRT_CHANNEL_SELECT_CLAIMING)
		) {
			break;
		}
		if (
			(pPrepare != NULL) &&
			!pPrepare(pWaitData)
		) {
			(void)__xrtChannelSelectStop(
				&tSelect,
				XWAIT_ERROR
			);
			continue;
		}
		if (
			__xrtChannelSelectWinner(
				&tSelect
			) == XRT_CHANNEL_SELECT_NONE
		) {
			__xrtChannelSelectTryWaiters(
				pWaiters,
				iCount,
				iStart
			);
		}

		iWinner = __xrtChannelSelectWinner(&tSelect);
		if (
			(iWinner != XRT_CHANNEL_SELECT_NONE) &&
			(iWinner != XRT_CHANNEL_SELECT_CLAIMING)
		) {
			break;
		}
		iStop = __xrtChannelSelectStopReason(
			iDeadline,
			pCancel
		);
		if (
			(iStop != XWAIT_OK) &&
			__xrtChannelSelectStop(&tSelect, iStop)
		) {
			continue;
		}

		iWait = pWait(pWaitData, iDeadline);
		if ( iWait != XWAIT_OK ) {
			(void)__xrtChannelSelectStop(
				&tSelect,
				iWait
			);
		}
	}

	__xrtChannelSelectUnregisterAll(pWaiters, iCount);
	#if defined(XRT_FEATURE_CHANNEL_SELECT_CANCEL)
		xrtCancelUnwatch(pWatch);
	#endif
	iWinner = __xrtChannelSelectWinner(&tSelect);
	if ( iWinner <= XRT_CHANNEL_SELECT_MAX_INDEX ) {
		tTry = __xrtChannelSelectChosen(
			iWinner,
			pWaiters[iWinner].Result
		);
	} else {
		tTry = __xrtChannelSelectEmpty(tSelect.StopResult);
	}
	if ( bAllocated ) {
		xrtFree(pWaiters);
	}
	return tTry;
}



/* 唤醒当前 Channel 上注册的全部 Select。 */
void __xrtChannelNotifySelectLocked(xrt_channel_impl* pImpl)
{
	xrt_channel_select_waiter* pWaiter;

	if ( pImpl == NULL ) {
		return;
	}
	pWaiter = pImpl->SelectWaiters;
	if ( pWaiter == NULL ) return;
	do {
		__xrtChannelSelectNotifyLocked(pImpl,pWaiter->Select);
		pWaiter = pWaiter->Next;
	} while ( pWaiter != pImpl->SelectWaiters );
}



/* 尝试独占一次 Select 提交。 */
bool __xrtChannelSelectClaim(xrt_channel_select_waiter* pWaiter)
{
	uint32 iExpected = XRT_CHANNEL_SELECT_NONE;

	return
		(pWaiter != NULL) &&
		xrtAtomic32CompareExchange(
			&pWaiter->Select->Winner,
			&iExpected,
			XRT_CHANNEL_SELECT_CLAIMING,
			XMEMORY_ACQ_REL,
			XMEMORY_ACQUIRE
		);
}



/* 发布一个已经完成的 Select case 并唤醒选择者。 */
void __xrtChannelSelectCommit(
	xrt_channel_select_waiter* pWaiter,
	xchannelresult iResult
)
{
	pWaiter->Result = iResult;
	xrtAtomic32Store(
		&pWaiter->Select->Winner,
		pWaiter->Index,
		XMEMORY_RELEASE
	);
	__xrtChannelSelectNotifyLocked((xrt_channel_impl*)pWaiter->Channel,pWaiter->Select);
}



/* 放弃尚未完成的临时 Select 提交权。 */
void __xrtChannelSelectAbort(xrt_channel_select_waiter* pWaiter)
{
	xrtAtomic32Store(
		&pWaiter->Select->Winner,
		XRT_CHANNEL_SELECT_NONE,
		XMEMORY_RELEASE
	);
	__xrtChannelSelectNotifyPeersLocked((xrt_channel_impl*)pWaiter->Channel,pWaiter);
}



/* 构造一个发送 case。 */
XRT_API xchannelcase xrtChannelCaseSend(
	xchannel* pChannel,
	ptr pItem
)
{
	xchannelcase tCase;

	tCase.Channel = pChannel;
	tCase.Operation = XCHANNEL_OP_SEND;
	tCase.Value = pItem;
	tCase.Output = NULL;
	return tCase;
}



/* 构造一个接收 case。 */
XRT_API xchannelcase xrtChannelCaseRecv(
	xchannel* pChannel,
	ptr* pItem
)
{
	xchannelcase tCase;

	tCase.Channel = pChannel;
	tCase.Operation = XCHANNEL_OP_RECV;
	tCase.Value = NULL;
	tCase.Output = pItem;
	return tCase;
}



#if defined(XRT_FEATURE_CHANNEL_SELECT)

/* 原生事件驱动只在真正需要阻塞时初始化事件。 */
typedef struct xrt_channel_select_event {
	xevent Event;
	bool Initialized;
} xrt_channel_select_event;



/* Channel 状态变化时设置本次 Select 的原生事件。 */
static void __xrtChannelSelectEventWake(ptr pData)
{
	xrt_channel_select_event* pEvent =
		(xrt_channel_select_event*)pData;

	if ( pEvent->Initialized ) {
		(void)xrtEventSet(&pEvent->Event);
	}
}



/* 首次调用初始化事件，后续调用清除上轮通知。 */
static bool __xrtChannelSelectEventPrepare(ptr pData)
{
	xrt_channel_select_event* pEvent =
		(xrt_channel_select_event*)pData;

	if ( !pEvent->Initialized ) {
		if ( !xrtEventInit(&pEvent->Event, true, false) ) {
			return false;
		}
		pEvent->Initialized = true;
		return true;
	}
	return xrtEventReset(&pEvent->Event);
}



/* 在原生事件上等待到指定单调时钟截止时间。 */
static xwaitresult __xrtChannelSelectEventWait(
	ptr pData,
	double iDeadline
)
{
	xrt_channel_select_event* pEvent =
		(xrt_channel_select_event*)pData;

	return __xrtEventWaitUntil(&pEvent->Event, iDeadline);
}



/* 使用原生事件执行同步 Select，并在返回前释放事件。 */
static xchannelselectresult __xrtChannelSelectEvent(
	const xchannelcase* pCases,
	size_t iCount,
	double iDeadline,
	ptr pCancel
)
{
	xrt_channel_select_event tEvent;
	xchannelselectresult tResult;

	/* 非法时限必须在轮转和提交任何就绪 case 之前拒绝。 */
	if ( !__xrtWaitValid(iDeadline) ) {
		return __xrtChannelSelectEmpty(XWAIT_ERROR);
	}
	tEvent.Initialized = false;
	tResult = __xrtChannelSelectWait(
		pCases,
		iCount,
		iDeadline,
		pCancel,
		__xrtChannelSelectEventWake,
		__xrtChannelSelectEventPrepare,
		__xrtChannelSelectEventWait,
		&tEvent
	);
	if ( tEvent.Initialized ) {
		(void)xrtEventUnit(&tEvent.Event);
	}
	return tResult;
}



/* 公平地尝试全部 case。 */
XRT_API xchannelselectresult xrtChannelSelectTry(
	const xchannelcase* pCases,
	size_t iCount
)
{
	size_t iStart;

	return __xrtChannelSelectTryCases(pCases, iCount, &iStart);
}



/* 等待任意一个 case 原子提交。 */
XRT_API xchannelselectresult xrtChannelSelect(
	const xchannelcase* pCases,
	size_t iCount
)
{
	return __xrtChannelSelectEvent(
		pCases,
		iCount,
		INFINITY,
		NULL
	);
}



/* 在相对毫秒数内等待任意一个 case 原子提交。 */
XRT_API xchannelselectresult xrtChannelSelectFor(
	const xchannelcase* pCases,
	size_t iCount,
	int64 iTimeout
)
{
	if ( iTimeout == 0 ) return xrtChannelSelectTry(pCases, iCount);
	return __xrtChannelSelectEvent(pCases, iCount, __xrtWaitAfter(iTimeout), NULL);
}



/* 等待任意一个 case 原子提交到指定截止时间。 */
XRT_API xchannelselectresult __xrtChannelSelectUntil(
	const xchannelcase* pCases,
	size_t iCount,
	double iDeadline
)
{
	return __xrtChannelSelectEvent(pCases, iCount, iDeadline, NULL);
}



#if defined(XRT_FEATURE_CHANNEL_SELECT_CANCEL)

/* 等待任意 case 提交，并允许取消未提交的选择。 */
XRT_API xchannelselectresult __xrtChannelSelectUntilCancel(
	const xchannelcase* pCases,
	size_t iCount,
	double iDeadline,
	xcancel* pCancel
)
{
	return __xrtChannelSelectEvent(pCases, iCount, iDeadline, pCancel);
}



/* 在相对毫秒数内等待可取消的选择。 */
XRT_API xchannelselectresult xrtChannelSelectForCancel(
	const xchannelcase* pCases,
	size_t iCount,
	int64 iTimeout,
	xcancel* pCancel
)
{
	if ( iTimeout == 0 ) {
		xchannelselectresult tResult = xrtChannelSelectTry(pCases, iCount);
		if ( tResult.Wait == XWAIT_TIMEOUT && pCancel && xrtCancelRequested(pCancel) ) {
			tResult.Wait = XWAIT_CANCELLED;
		}
		return tResult;
	}
	return __xrtChannelSelectEvent(pCases, iCount, __xrtWaitAfter(iTimeout), pCancel);
}

#endif

#endif

#endif
