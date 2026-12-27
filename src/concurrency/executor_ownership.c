#include "../internal/xrt_executor.h"

#if defined(XRT_FEATURE_EXECUTOR)

void __xrtExecutorMutationBegin(xrtownershipscope* pScope)
{ if (!xrtOwnershipMutationBegin(pScope)) abort(); }
void __xrtExecutorMutationEnd(xrtownershipscope* pScope)
{ if (!xrtOwnershipScopeEnd(pScope)) abort(); }
void __xrtExecutorOwnershipBegin(xexecutor* pExecutor, xrtownershipscope* pScope)
{
	__xrtExecutorMutationBegin(pScope);
	if (!xrtMutexLock(&pExecutor->OwnershipLock)) abort();
}
void __xrtExecutorOwnershipEnd(xexecutor* pExecutor, xrtownershipscope* pScope)
{
	if (!xrtMutexUnlock(&pExecutor->OwnershipLock)) abort();
	__xrtExecutorMutationEnd(pScope);
}

/* 为每个槽位预留一个可计数的引用，冻结时可以直接加上未固定的排队项。 */
static inline bool __xrtExecutorCanRetain(const xexecutor* pExecutor)
{
	return pExecutor->References && pExecutor->References < SIZE_MAX - pExecutor->SlotCount;
}

/* 调用者已进入 mutation。这里只登记引用，不在提交尚未退出时触发错误回调。 */
bool __xrtExecutorTryEnterInMutation(xexecutor* pExecutor, bool bTerminal)
{
	if (!xrtMutexLock(&pExecutor->OwnershipLock)) abort();
	bool bEntered = pExecutor->Initialized && __xrtExecutorCanRetain(pExecutor) &&
		pExecutor->Entries < SIZE_MAX && !pExecutor->Retiring && !pExecutor->Joining &&
		(!pExecutor->Retired || bTerminal) && (!pExecutor->OwnershipCleared || bTerminal);
	if (bEntered) { ++pExecutor->References; ++pExecutor->Entries; }
	if (!xrtMutexUnlock(&pExecutor->OwnershipLock)) abort();
	return bEntered;
}

bool __xrtExecutorEnter(xexecutor* pExecutor, bool bTerminal)
{
	xrtownershipscope Mutation = {0};
	if (!pExecutor) { __xrtErrorSetInvalidArgument(); return false; }
	__xrtExecutorMutationBegin(&Mutation);
	bool bEntered = __xrtExecutorTryEnterInMutation(pExecutor, bTerminal);
	__xrtExecutorMutationEnd(&Mutation);
	if (!bEntered) __xrtErrorSetInvalidState();
	return bEntered;
}
static void __xrtExecutorDropLocked(xexecutor* pExecutor)
{
	if (!pExecutor->References) abort();
	bool bLast = --pExecutor->References == 0;
	if (bLast && (!pExecutor->Retired || pExecutor->OwnerHeld || pExecutor->Entries ||
		!__xrtExecutorIdle(pExecutor) || pExecutor->Callbacks || pExecutor->StartedThreads ||
		pExecutor->ExitData || pExecutor->ExitPolicy)) abort();
	if (!xrtMutexUnlock(&pExecutor->OwnershipLock)) abort();
	if (bLast) {
		for (uint32 i = 0; i < pExecutor->ThreadCount; ++i)
			__xrtSpinUnit(&pExecutor->Workers[i].Lock);
		if (!xrtCondUnit(&pExecutor->Idle) || !xrtCondUnit(&pExecutor->Work) ||
			!xrtMutexUnit(&pExecutor->SleepLock) || !xrtMutexUnit(&pExecutor->OwnershipLock)) abort();
		xrtFree(pExecutor);
	}
}
void __xrtExecutorRelease(const void* pData)
{
	xexecutor* pExecutor = (xexecutor*)pData; xrtownershipscope Mutation = {0};
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	__xrtExecutorDropLocked(pExecutor);
	__xrtExecutorMutationEnd(&Mutation);
}
void __xrtExecutorLeave(xexecutor* pExecutor)
{
	xrtownershipscope Mutation = {0}; __xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	if (!pExecutor->Entries) abort();
	--pExecutor->Entries; __xrtExecutorDropLocked(pExecutor);
	__xrtExecutorMutationEnd(&Mutation);
}

/* 在现有 mutation 内释放引用。归还槽位时，工作线程可同时取走下一项。 */
xrt_executor_job* __xrtExecutorJobReleaseInMutation(xrt_executor_job* pJob, xrt_executor_worker* pWorker)
{
	int32 iRefs = xrtRefRelease(&pJob->RefCount);
	if (iRefs < 0) abort();
	if (iRefs) return NULL;

	xrt_executor_worker* pOwner = pJob->Owner;
	xexecutor* pExecutor = pOwner->Executor;
	bool bPinned = pJob->ShellPin;
	if (!pJob->Finished || pJob->Active || pJob->Data || pJob->Destroy || pJob->DestroyContext) abort();
	/* 归还槽位后它可立即复用，之后只使用已保存的执行器和引用标志。 */
	pJob->Proc = NULL; pJob->DataPolicy = NULL; pJob->OwnershipClaim = NULL;
	pJob->ShellPin = false; pJob->OwnershipCleared = false; pJob->Finished = false; pJob->Previous = NULL;

	xrt_executor_job* pNext = NULL;
	/* 窃取任务完成后先取本地队尾，再借归还槽位的锁继续取原队首。 */
	if (pWorker && pOwner != pWorker) {
		__xrtSpinLock(&pWorker->Lock);
		pNext = __xrtExecutorPopLocked(pWorker, true);
		__xrtSpinUnlock(&pWorker->Lock);
	}
	__xrtSpinLock(&pOwner->Lock);
	pJob->Next = pOwner->Free; pOwner->Free = pJob; ++pOwner->FreeCount;
	if (pOwner == pWorker) pNext = __xrtExecutorPopLocked(pOwner, true);
	else if (pWorker && !pNext) pNext = __xrtExecutorPopLocked(pOwner, false);
	__xrtSpinUnlock(&pOwner->Lock);
	if (bPinned) {
		if (!xrtMutexLock(&pExecutor->OwnershipLock)) abort();
		__xrtExecutorDropLocked(pExecutor);
	}
	return pNext;
}

/* 收集器可在执行器退出之后归还引用，需要独立进入 mutation。 */
static void __xrtExecutorJobRelease(const void* pData)
{
	xrtownershipscope Mutation = {0};
	__xrtExecutorMutationBegin(&Mutation);
	(void)__xrtExecutorJobReleaseInMutation((xrt_executor_job*)pData, NULL);
	__xrtExecutorMutationEnd(&Mutation);
}

bool __xrtExecutorIdle(const xexecutor* pExecutor)
{
	uint64 iSubmitted = xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_ACQUIRE);
	uint64 iLoad = xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE);
	return !(uint32)iLoad && !__xrtExecutorQueued(iSubmitted, iLoad);
}

bool __xrtExecutorRetire(xexecutor* pExecutor, size_t iEntries)
{
	xrtownershipscope Mutation = {0}; __xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	if (pExecutor->Retired) { __xrtExecutorOwnershipEnd(pExecutor, &Mutation); return true; }
	if (!pExecutor->Joined || pExecutor->Joining || pExecutor->Retiring || pExecutor->Entries != iEntries ||
		pExecutor->Callbacks || !__xrtExecutorIdle(pExecutor)) {
		__xrtExecutorOwnershipEnd(pExecutor, &Mutation); return false;
	}
	pExecutor->Retiring = true; uint32 iThreads = pExecutor->StartedThreads;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	for (uint32 i = 0; i < iThreads; ++i) {
		xrt_executor_worker* pWorker = &pExecutor->Workers[i];
		if (!pWorker->Exited || pWorker->Parked) abort();
		xrtThreadDestroy(pWorker->Thread); pWorker->Thread = NULL;
	}
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	ptr pExitData = pExecutor->ExitData;
	const xexecutorworkerexitownershipv1* pExitPolicy = pExecutor->ExitPolicy;
	pExecutor->ExitData = NULL; pExecutor->ExitPolicy = NULL;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	if (pExitPolicy) pExitPolicy->Drop(pExitData, NULL);
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	pExecutor->StartedThreads = 0; pExecutor->Retired = true; pExecutor->Retiring = false;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation); return true;
}

static bool __xrtExecutorOwnershipCount(const void* pData, size_t* pCount)
{
	const xexecutor* pExecutor = pData;
	if (!pExecutor || !pCount || !pExecutor->Initialized || !pExecutor->References ||
		pExecutor->Entries || pExecutor->Callbacks || pExecutor->Destroying || pExecutor->Joining ||
		pExecutor->Retiring || pExecutor->OwnershipCleared ||
		(xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) & XRT_EXECUTOR_SUBMIT_COUNT)) return false;
	uint64 iLoad = xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE);
	size_t iQueued = __xrtExecutorQueued(xrtAtomic64Load(&pExecutor->Submitted, XMEMORY_ACQUIRE), iLoad);
	if ((uint32)iLoad || iQueued > pExecutor->SlotCount || iQueued > SIZE_MAX - pExecutor->References) return false;
	if (pExecutor->Retired) {
		if (!pExecutor->Joined || pExecutor->StartedThreads || iQueued ||
			xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) != XRT_EXECUTOR_CLOSED) return false;
	} else if (pExecutor->StartedThreads != pExecutor->ThreadCount) return false;
	size_t iRefs = pExecutor->References;
	size_t iSeen = 0; uint32 iExited = 0;
	for (uint32 i = 0; i < pExecutor->ThreadCount; ++i) {
		const xrt_executor_worker* pWorker = &pExecutor->Workers[i];
		if (pWorker->Executor != pExecutor || (pExecutor->Retired ? pWorker->Thread != NULL : pWorker->Thread == NULL) ||
			(pWorker->Exited ? pWorker->Parked : pExecutor->Joined)) return false;
		if (pWorker->Exited) ++iExited;
		size_t iJobs = 0; const xrt_executor_job* pTail = NULL;
		for (const xrt_executor_job* pJob = pWorker->Head; pJob; pJob = pJob->Next) {
			if (iJobs++ == pWorker->Queued || pJob->Owner != pWorker || pJob->Active ||
				pJob->Finished || pJob->OwnershipCleared || pJob->Previous != pTail ||
				__xrtAtomicRefLoad(&pJob->RefCount) <= 0) return false;
			/* 未固定的排队槽位由未完成任务数保活，每个槽位计入一个实际引用。 */
			if (!pJob->ShellPin) ++iRefs;
			pTail = pJob;
		}
		if (iJobs != pWorker->Queued || pTail != pWorker->Tail || iJobs > iQueued - iSeen) return false;
		iSeen += iJobs;
	}
	if (iSeen != iQueued || iExited != xrtAtomic32Load(&pExecutor->ExitedWorkers, XMEMORY_ACQUIRE) ||
		(pExecutor->ExitData == NULL) != (pExecutor->ExitPolicy == NULL)) return false;
	*pCount = iRefs; return true;
}
static bool __xrtExecutorOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xexecutor* pExecutor = pData; size_t iCount;
	if (!pVisit || !__xrtExecutorOwnershipCount(pData, &iCount)) return false;
	if (pExecutor->ExitPolicy && !pVisit((xrtownershipref){pExecutor->ExitData, pExecutor->ExitPolicy->Ops}, pContext)) return false;
	for (uint32 i = 0; i < pExecutor->ThreadCount; ++i)
		for (const xrt_executor_job* pJob = pExecutor->Workers[i].Head; pJob; pJob = pJob->Next)
			if (!pVisit(__xrtExecutorJobOwnership(pJob), pContext)) return false;
	return true;
}
static const xrtownershipops __xrtExecutorOwnershipOps = {
	__xrtExecutorOwnershipCount, __xrtExecutorOwnershipTrace
};
XRT_API xrtownershipref xrtExecutorOwnership(const xexecutor* pExecutor)
{ return (xrtownershipref){pExecutor, pExecutor ? &__xrtExecutorOwnershipOps : NULL}; }
static bool __xrtExecutorOwnershipBusy(const void* pData)
{
	const xexecutor* pExecutor = pData;
	return pExecutor && pExecutor->Initialized && pExecutor->References &&
		!pExecutor->OwnershipCleared && !pExecutor->Retired &&
		(pExecutor->Entries || pExecutor->Callbacks || pExecutor->Destroying || pExecutor->Joining ||
		 pExecutor->Retiring || (uint32)xrtAtomic64Load(&pExecutor->Load, XMEMORY_ACQUIRE));
}
XRT_API const xrtownershipquiescencev1* xrtExecutorOwnershipQuiescenceV1Get(void)
{
	static const xrtownershipquiescencev1 Policy = {sizeof(Policy), &__xrtExecutorOwnershipOps, __xrtExecutorOwnershipBusy};
	return &Policy;
}
static bool __xrtExecutorHold(const void* pData)
{
	xexecutor* pExecutor = (xexecutor*)pData; xrtownershipscope Mutation = {0}; bool bHeld = false;
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	if (__xrtExecutorCanRetain(pExecutor) && !pExecutor->OwnershipCleared) {
		++pExecutor->References; bHeld = true;
	}
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation); return bHeld;
}
static bool __xrtExecutorClaim(const void* pData, const void* pToken)
{
	xexecutor* pExecutor = (xexecutor*)pData;
	if (!pToken || pExecutor->OwnershipCleared ||
		(pExecutor->OwnershipClaim && pExecutor->OwnershipClaim != pToken)) return false;
	pExecutor->OwnershipClaim = pToken; return true;
}
static void __xrtExecutorRestore(const void* pData, const void* pToken)
{
	xexecutor* pExecutor = (xexecutor*)pData;
	if (!pToken || pExecutor->OwnershipClaim != pToken || pExecutor->OwnershipCleared) abort();
	pExecutor->OwnershipClaim = NULL;
}
static bool __xrtExecutorPreparationReady(const void* pData)
{
	const xexecutor* pExecutor = pData;
	return pExecutor->Joined && !pExecutor->Joining && !pExecutor->Destroying && !pExecutor->Retiring &&
		!pExecutor->Entries && !pExecutor->Callbacks && __xrtExecutorIdle(pExecutor) &&
		xrtAtomic32Load(&pExecutor->Submitters, XMEMORY_ACQUIRE) == XRT_EXECUTOR_CLOSED;
}
static xrtownershipprepareresult __xrtExecutorPrepare(const void* pData, const void* pToken)
{
	xexecutor* pExecutor = (xexecutor*)pData; xrtownershipscope Freeze = {0}, Mutation = {0};
	if (!xrtOwnershipFreezeTryBegin(&Freeze)) return XRT_OWNERSHIP_PREPARE_BUSY;
	if (!pToken || pExecutor->OwnershipClaim != pToken || pExecutor->OwnershipCleared) abort();
	bool bReady = __xrtExecutorPreparationReady(pData);
	bool bJoin = !pExecutor->Entries && !pExecutor->Callbacks && !pExecutor->Destroying &&
		!pExecutor->Joining && !pExecutor->Retiring;
	if (!bReady && bJoin) {
		/* 独占冻结且没有在途 API 调用，可以直接完成关闭。 */
		xrtAtomic32Store(&pExecutor->Submitters, XRT_EXECUTOR_CLOSED, XMEMORY_SEQ_CST);
		bJoin = __xrtExecutorIdle(pExecutor);
		if (bJoin) xrtAtomic32Store(&pExecutor->Shutdown, 1, XMEMORY_RELEASE);
		__xrtExecutorWake(pExecutor, true);
		for (uint32 i = 0; i < pExecutor->StartedThreads; ++i)
			if (!pExecutor->Workers[i].Exited || pExecutor->Workers[i].Parked) bJoin = false;
		if (bJoin) pExecutor->Joining = true;
	}
	__xrtExecutorMutationEnd(&Freeze);
	if (bReady) return XRT_OWNERSHIP_PREPARE_READY;
	if (!bJoin) return XRT_OWNERSHIP_PREPARE_BUSY;
	bool bJoined = true, bFailed = false;
	for (uint32 i = 0; i < pExecutor->StartedThreads; ++i) {
		xwaitresult Result = xrtThreadWaitFor(pExecutor->Workers[i].Thread, 0);
		if (Result != XWAIT_OK) { bJoined = false; if (Result != XWAIT_TIMEOUT) bFailed = true; }
	}
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	pExecutor->Joining = false; pExecutor->Joined = bJoined;
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	return bFailed ? XRT_OWNERSHIP_PREPARE_FAILED : bJoined ? XRT_OWNERSHIP_PREPARE_READY : XRT_OWNERSHIP_PREPARE_BUSY;
}
static void __xrtExecutorClear(const void* pData, const void* pToken)
{
	xexecutor* pExecutor = (xexecutor*)pData;
	if (!pToken || pExecutor->OwnershipClaim != pToken || pExecutor->OwnershipCleared ||
		!__xrtExecutorPreparationReady(pData)) abort();
	pExecutor->OwnershipCleared = true;
}
static bool __xrtExecutorFinish(const void* pData, const void* pToken)
{
	xexecutor* pExecutor = (xexecutor*)pData;
	if (!pToken || pExecutor->OwnershipClaim != pToken || !pExecutor->OwnershipCleared) abort();
	return __xrtExecutorRetire(pExecutor, 0);
}
XRT_API const xrtownershipadapterv1* xrtExecutorOwnershipAdapterV2(
	xrtownershipref Reference, const xexecutorworkerexitownershipv1* const* pPolicies,
	size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtExecutorHold, __xrtExecutorRelease,
		__xrtExecutorClaim, __xrtExecutorRestore, NULL, __xrtExecutorClear, __xrtExecutorFinish};
	static const xrtownershippreparationv1 Preparation = {sizeof(Preparation), &Adapter,
		__xrtExecutorPreparationReady, __xrtExecutorPrepare};
	size_t iCount;
	if (!ppPreparation || !Reference.Data || Reference.Ops != &__xrtExecutorOwnershipOps ||
		(iPolicyCount && !pPolicies)) return NULL;
	const xexecutor* pExecutor = Reference.Data;
	if (pExecutor->ExitPolicy) {
		bool bKnown = false;
		for (size_t i = 0; i < iPolicyCount; ++i) if (pPolicies[i] == pExecutor->ExitPolicy) { bKnown = true; break; }
		if (!bKnown) return NULL;
	}
	if (!__xrtExecutorOwnershipCount(Reference.Data, &iCount)) return NULL;
	*ppPreparation = &Preparation; return &Adapter;
}
XRT_API const xrtownershipadapterv1* xrtExecutorOwnershipAdapterV1(
	xrtownershipref Reference, const xrtownershippreparationv1** ppPreparation)
{ return xrtExecutorOwnershipAdapterV2(Reference, NULL, 0, ppPreparation); }

static bool __xrtExecutorJobCount(const void* pData, size_t* pCount)
{
	const xrt_executor_job* pJob = pData; int32 iRefs;
	if (!pJob || !pCount || !pJob->DataPolicy || pJob->Active || pJob->OwnershipCleared) return false;
	iRefs = __xrtAtomicRefLoad(&pJob->RefCount);
	if (iRefs <= 0) return false;
	*pCount = (size_t)iRefs; return true;
}
static bool __xrtExecutorJobTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xrt_executor_job* pJob = pData; size_t iCount;
	return pVisit && __xrtExecutorJobCount(pData, &iCount) &&
		pVisit(xrtExecutorOwnership(pJob->Owner->Executor), pContext) &&
		(!pJob->Data || pVisit((xrtownershipref){pJob->Data, pJob->DataPolicy->Ops}, pContext));
}
static const xrtownershipops __xrtExecutorJobOps = {__xrtExecutorJobCount, __xrtExecutorJobTrace};
xrtownershipref __xrtExecutorJobOwnership(const xrt_executor_job* pJob)
{ return (xrtownershipref){pJob, pJob ? &__xrtExecutorJobOps : NULL}; }
static bool __xrtExecutorJobBusy(const void* pData)
{
	const xrt_executor_job* pJob = pData;
	return pJob && __xrtAtomicRefLoad(&pJob->RefCount) > 0 && !pJob->OwnershipCleared && pJob->Active;
}
XRT_API const xrtownershipquiescencev1* xrtExecutorJobOwnershipQuiescenceV1Get(void)
{
	static const xrtownershipquiescencev1 Policy = {sizeof(Policy), &__xrtExecutorJobOps, __xrtExecutorJobBusy};
	return &Policy;
}
/* 只有外部固定的槽位才能活过工作完成。首次固定时将其执行器引用
 * 记入 References，所有外部持有者共用，到槽位真正回收时归还。 */
static bool __xrtExecutorJobHold(const void* pData)
{
	xrt_executor_job* pJob = (xrt_executor_job*)pData;
	xexecutor* pExecutor = pJob->Owner->Executor;
	xrtownershipscope Mutation = {0};
	__xrtExecutorOwnershipBegin(pExecutor, &Mutation);
	bool bHeld = !pJob->OwnershipCleared &&
		(pJob->ShellPin || __xrtExecutorCanRetain(pExecutor)) &&
		xrtRefRetain(&pJob->RefCount) >= 0;
	if (bHeld && !pJob->ShellPin) {
		++pExecutor->References;
		pJob->ShellPin = true;
	}
	__xrtExecutorOwnershipEnd(pExecutor, &Mutation);
	return bHeld;
}
static bool __xrtExecutorJobClaim(const void* pData, const void* pToken)
{
	xrt_executor_job* pJob = (xrt_executor_job*)pData;
	if (!pToken || pJob->OwnershipCleared || (pJob->OwnershipClaim && pJob->OwnershipClaim != pToken)) return false;
	pJob->OwnershipClaim = pToken; return true;
}
static void __xrtExecutorJobRestore(const void* pData, const void* pToken)
{
	xrt_executor_job* pJob = (xrt_executor_job*)pData;
	if (!pToken || pJob->OwnershipClaim != pToken || pJob->OwnershipCleared) abort();
	pJob->OwnershipClaim = NULL;
}
static bool __xrtExecutorJobReady(const void* pData)
{ const xrt_executor_job* pJob = pData; return pJob->Finished && !pJob->Active; }
static xrtownershipprepareresult __xrtExecutorJobPrepare(const void* pData, const void* pToken)
{
	const xrt_executor_job* pJob = pData; xrtownershipscope Freeze = {0};
	if (!xrtOwnershipFreezeTryBegin(&Freeze)) return XRT_OWNERSHIP_PREPARE_BUSY;
	if (!pToken || pJob->OwnershipClaim != pToken || pJob->OwnershipCleared) abort();
	bool bReady = __xrtExecutorJobReady(pData); __xrtExecutorMutationEnd(&Freeze);
	return bReady ? XRT_OWNERSHIP_PREPARE_READY : XRT_OWNERSHIP_PREPARE_BUSY;
}
static void __xrtExecutorJobClear(const void* pData, const void* pToken)
{
	xrt_executor_job* pJob = (xrt_executor_job*)pData;
	if (!pToken || pJob->OwnershipClaim != pToken || pJob->OwnershipCleared || !__xrtExecutorJobReady(pData) ||
		pJob->Data || pJob->Destroy || pJob->DestroyContext) abort();
	pJob->OwnershipCleared = true;
}
static bool __xrtExecutorJobFinish(const void* pData, const void* pToken)
{
	const xrt_executor_job* pJob = pData;
	if (!pToken || pJob->OwnershipClaim != pToken || !pJob->OwnershipCleared) abort();
	return true;
}
XRT_API const xrtownershipadapterv1* xrtExecutorJobOwnershipAdapterV1(
	xrtownershipref Reference, const xexecutordataownershipv1* const* pPolicies,
	size_t iPolicyCount, const xrtownershippreparationv1** ppPreparation)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtExecutorJobHold, __xrtExecutorJobRelease,
		__xrtExecutorJobClaim, __xrtExecutorJobRestore, NULL, __xrtExecutorJobClear, __xrtExecutorJobFinish};
	static const xrtownershippreparationv1 Preparation = {sizeof(Preparation), &Adapter,
		__xrtExecutorJobReady, __xrtExecutorJobPrepare};
	if (!Reference.Data || Reference.Ops != &__xrtExecutorJobOps || !ppPreparation ||
		(iPolicyCount && !pPolicies)) return NULL;
	const xrt_executor_job* pJob = Reference.Data;
	const xexecutordataownershipv1* pPolicy = pJob->DataPolicy; bool bKnown = false;
	for (size_t i = 0; i < iPolicyCount; ++i) if (pPolicies[i] && pPolicies[i] == pPolicy) { bKnown = true; break; }
	if (!bKnown || pPolicy->size != sizeof(*pPolicy) || !pPolicy->Proc || !pPolicy->Drop ||
		!pPolicy->Ops || !pPolicy->Ops->Count || !pPolicy->Ops->Trace || pJob->Proc != pPolicy->Proc ||
		pJob->Active || pJob->OwnershipCleared || __xrtAtomicRefLoad(&pJob->RefCount) <= 0) return NULL;
	if (pJob->Finished ? (pJob->Data || pJob->Destroy || pJob->DestroyContext) :
		(!pJob->Data || pJob->Destroy != pPolicy->Drop || pJob->DestroyContext)) return NULL;
	*ppPreparation = &Preparation; return &Adapter;
}

#endif
