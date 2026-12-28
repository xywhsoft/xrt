#include "../internal/xrt_cancel.h"



#if defined(XRT_FEATURE_CANCEL)

/* Windows TinyCC 不内联读取函数。x86 对齐的 32 位易变读取配合
 * 编译器屏障提供 acquire 顺序，避免每层令牌都调用一次函数。 */
#if defined(__TINYC__) && (defined(_WIN32) || defined(_WIN64)) && \
	(defined(__x86_64__) || defined(__i386__))
	#define __xrtCancelFlagLoad(p) ({ int32 iFlag = *(p); __asm__ volatile ("" ::: "memory"); iFlag; })
#else
	#define __xrtCancelFlagLoad __xrtAtomicRefLoad
#endif

/* 一个父链节点只挂入对应令牌的监听链表。 */
typedef struct xcancelnode {
	struct xcancelnode* Next;
	struct xcancelwatch* Watch;
	struct xcancel* Cancel;
	/* 指向持有本节点的链表槽，摘下后置空。 */
	struct xcancelnode** Link;
} xcancelnode;



/* 取消令牌保留父令牌，并用互斥锁保护监听链表。 */
struct xcancel {
	volatile int32 RefCount;
	volatile int32 Requested; /* 仅 1 表示已取消，-1 表示满队列检查过但尚未取消。 */
	xmutex Lock;
	struct xcancel* Parent;
	xcancelnode* WatchHead;
	size_t ActiveRequests;
	const void* OwnershipClaim;
	bool OwnershipCleared;
};



#if defined(XRT_FEATURE_TASK_POOL)
/* 只合并满队列检查过的令牌的取消，避免被拒任务销毁私有令牌时反复失效。
 * 各池共用版本，锁只保护版本推进和读取。回绕为 0 后永久恢复逐项检查。 */
static volatile int32 __xrtCancelQueueDirty;



uint64 __xrtCancelQueueStamp(void)
{
	static xrt_spinlock Lock = XRT_INTERNAL_SPIN_INIT;
	static uint64 Epoch = 2;
	uint64 Result;

	__xrtSpinLock(&Lock);
	if ( __xrtCancelFlagLoad(&__xrtCancelQueueDirty) && Epoch ) {
		(void)__xrtAtomicRefCompareExchange(&__xrtCancelQueueDirty, 0, 1);
		Epoch++;
	}
	Result = Epoch;
	__xrtSpinUnlock(&Lock);
	return Result;
}



bool __xrtCancelQueueCheck(xcancel* pCancel)
{
	/* Windows TinyCC 不内联 CAS，长队列逐项调用的开销高。与通用路径相同，
	 * 只有从 0 改为 -1 才能标记，返回原值以免覆盖并发取消。 */
	for ( ; pCancel != NULL; pCancel = pCancel->Parent ) {
		int32 iState;

		#if defined(__TINYC__) && (defined(_WIN32) || defined(_WIN64)) && \
			(defined(__x86_64__) || defined(__i386__))
			__asm__ volatile ("lock; cmpxchgl %2, %1"
				: "=a"(iState), "+m"(pCancel->Requested) : "r"(-1), "0"(0) : "cc", "memory");
		#else
			iState = __xrtAtomicRefCompareExchange(&pCancel->Requested, -1, 0);
		#endif
		if ( iState == 1 ) return true;
	}
	return false;
}



/* 先清标记，再令旧版本失效，最后发布取消。若期间有扫描重新标记，
 * 需要再次失效。独占回收路径也调用这里，不能加锁或分配内存。 */
static void __xrtCancelPublish(xcancel* pCancel)
{
	while ( __xrtAtomicRefCompareExchange(&pCancel->Requested, 1, 0) == -1 ) {
		(void)__xrtAtomicRefCompareExchange(&pCancel->Requested, 0, -1);
		(void)__xrtAtomicRefCompareExchange(&__xrtCancelQueueDirty, 1, 0);
	}
}
#else
	#define __xrtCancelPublish(p) ((void)__xrtAtomicRefCompareExchange(&(p)->Requested, 1, 0))
#endif



static bool __xrtCancelOwnershipCount(const void* pData, size_t* pCount)
{
	const xcancel* pCancel = (const xcancel*)pData;
	int32 iCount;
	if (pCancel == NULL || pCount == NULL || pCancel->ActiveRequests || pCancel->OwnershipCleared) return false;
	iCount = __xrtAtomicRefLoad(&pCancel->RefCount);
	if (iCount <= 0) return false;
	*pCount = (size_t)iCount; return true;
}

static bool __xrtCancelOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xcancel* pCancel = (const xcancel*)pData;
	if (pCancel == NULL || pVisit == NULL || pCancel->ActiveRequests || pCancel->OwnershipCleared) return false;
	return pCancel->Parent == NULL || pVisit(xrtCancelOwnership(pCancel->Parent), pContext);
}

static const xrtownershipops __xrtCancelOwnershipOps = {
	__xrtCancelOwnershipCount, __xrtCancelOwnershipTrace
};

XRT_API xrtownershipref xrtCancelOwnership(const xcancel* pCancel)
{
	xrtownershipref Result = {pCancel, pCancel != NULL ? &__xrtCancelOwnershipOps : NULL};
	return Result;
}

static bool __xrtCancelAdapterHold(const void* pData)
{ return xrtCancelRef((xcancel*)pData) != NULL; }
static void __xrtCancelAdapterDrop(const void* pData)
{ xrtCancelDestroy((xcancel*)pData); }
static bool __xrtCancelAdapterClaim(const void* pData, const void* pToken)
{ return pData != NULL && pToken != NULL && ((const xcancel*)pData)->WatchHead == NULL; }
static void __xrtCancelAdapterKeep(const void* pData, const void* pToken)
{ (void)pData; (void)pToken; }
XRT_API const xrtownershipadapterv1* xrtCancelOwnershipAdapterV1(xrtownershipref Reference)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter),
		__xrtCancelAdapterHold, __xrtCancelAdapterDrop, __xrtCancelAdapterClaim,
		__xrtCancelAdapterKeep, NULL, __xrtCancelAdapterKeep, NULL};
	const xcancel* pCancel;
	if (Reference.Ops != &__xrtCancelOwnershipOps || Reference.Data == NULL) return NULL;
	pCancel = (const xcancel*)Reference.Data;
	return pCancel->WatchHead == NULL && !pCancel->ActiveRequests && !pCancel->OwnershipCleared &&
		__xrtAtomicRefLoad(&pCancel->RefCount) > 0 ? &Adapter : NULL;
}
void __xrtCancelOwnershipCloseUnobserved(xcancel* pCancel)
{
	if (pCancel == NULL || pCancel->WatchHead != NULL) abort();
	__xrtCancelPublish(pCancel);
}

/* 监听对象集中保存回调状态和全部父链节点，避免逐节点分配。 */
struct xcancelwatch {
	volatile int32 RefCount;
	volatile int32 Triggered;
	xmutex Lock;
	xcond Idle;
	xcancel* Cancel;
	xcancelproc Proc;
	ptr Data;
	uint32 NodeCount;
	bool Armed;
	bool CallbackStarted;
	bool CallbackActive;
	bool CallbackThreadValid;
	bool Destroying;
	bool DeferredRelease;
	size_t Dispatching;
	bool UnwatchDone;
	const xcancelwatchownershipv1* OwnershipPolicy;
	const void* OwnershipClaim;
	bool OwnershipCleared;
	#if defined(_WIN32) || defined(_WIN64)
		DWORD CallbackThread;
	#else
		pthread_t CallbackThread;
	#endif
	xcancelnode Nodes[1];
};

static bool __xrtCancelWatchStable(const xcancelwatch* pWatch)
{
	return pWatch != NULL && pWatch->Armed && !pWatch->CallbackActive &&
		!pWatch->Dispatching && !pWatch->DeferredRelease && !pWatch->OwnershipCleared &&
		(!pWatch->Destroying || (pWatch->OwnershipPolicy != NULL && pWatch->UnwatchDone));
}


static bool __xrtCancelWatchOwnershipCount(const void* pData, size_t* pCount)
{
	const xcancelwatch* pWatch = (const xcancelwatch*)pData;
	int32 iCount;
	if (pCount == NULL || !__xrtCancelWatchStable(pWatch)) return false;
	iCount = __xrtAtomicRefLoad(&pWatch->RefCount);
	if (iCount <= 0) return false;
	*pCount = (size_t)iCount; return true;
}

static bool __xrtCancelWatchOwnershipTrace(const void* pData, xrtownershipvisitor pVisit, ptr pContext)
{
	const xcancelwatch* pWatch = (const xcancelwatch*)pData;
	if (pVisit == NULL || !__xrtCancelWatchStable(pWatch)) return false;
	return pVisit(xrtCancelOwnership(pWatch->Cancel), pContext) &&
		(pWatch->OwnershipPolicy == NULL || pVisit((xrtownershipref){pWatch->Data,
			pWatch->OwnershipPolicy->Ops}, pContext));
}

static const xrtownershipops __xrtCancelWatchOwnershipOps = {
	__xrtCancelWatchOwnershipCount, __xrtCancelWatchOwnershipTrace
};

/* Read only under whole-graph freeze. These native execution flags are not
 * lifecycle admission: an idle legacy/unknown observer still fails closed. */
static bool __xrtCancelWatchOwnershipBusy(const void* pData)
{
	const xcancelwatch* pWatch = pData;
	return pWatch && !pWatch->OwnershipCleared && (pWatch->CallbackActive ||
		pWatch->Dispatching || pWatch->DeferredRelease);
}
static bool __xrtCancelOwnershipBusy(const void* pData)
{
	const xcancel* pCancel = pData;
	if (!pCancel || pCancel->OwnershipCleared) return false;
	if (pCancel->ActiveRequests) return true;
	/* The list borrows native Watch storage, not its user Data. Do not call
	 * any observer policy, Count or Trace merely to recognize its dispatch. */
	for (const xcancelnode* pNode = pCancel->WatchHead; pNode; pNode = pNode->Next)
		if (__xrtCancelWatchOwnershipBusy(pNode->Watch)) return true;
	return false;
}
XRT_API const xrtownershipquiescencev1* xrtCancelOwnershipQuiescenceV1Get(void)
{
	static const xrtownershipquiescencev1 Policy = {sizeof(Policy),
		&__xrtCancelOwnershipOps, __xrtCancelOwnershipBusy};
	return &Policy;
}
XRT_API const xrtownershipquiescencev1* xrtCancelWatchOwnershipQuiescenceV1Get(void)
{
	static const xrtownershipquiescencev1 Policy = {sizeof(Policy),
		&__xrtCancelWatchOwnershipOps, __xrtCancelWatchOwnershipBusy};
	return &Policy;
}

XRT_API xrtownershipref xrtCancelWatchOwnership(const xcancelwatch* pWatch)
{
	xrtownershipref Result = {pWatch, pWatch != NULL ? &__xrtCancelWatchOwnershipOps : NULL};
	return Result;
}



/* 释放监听对象的一个内部引用。 */
static void __xrtCancelWatchRelease(xcancelwatch* pWatch)
{
	xcancel* pCancel; ptr pData; const xcancelwatchownershipv1* pPolicy;
	xrtownershipscope Mutation = {0};

	if (pWatch == NULL) return;
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	if (xrtRefRelease(&pWatch->RefCount) != 0) {
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		return;
	}
	pCancel = pWatch->Cancel;
	pData = pWatch->Data; pPolicy = pWatch->OwnershipPolicy;
	(void)xrtCondUnit(&pWatch->Idle);
	(void)xrtMutexUnit(&pWatch->Lock);
	xrtFree(pWatch);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if (pPolicy != NULL && pData != NULL) {
		xerror* pPrevious = xrtTakeError(); pPolicy->Drop(pData);
		__xrtErrorRestoreOwned(pPrevious);
	}
	xrtCancelDestroy(pCancel);
}



/* 判断当前线程是否正在执行指定监听的回调。 */
static bool __xrtCancelWatchIsCallbackThread(const xcancelwatch* pWatch)
{
	if ( !pWatch->CallbackThreadValid ) {
		return false;
	}
	#if defined(_WIN32) || defined(_WIN64)
		return pWatch->CallbackThread == GetCurrentThreadId();
	#else
		return pthread_equal(pWatch->CallbackThread, pthread_self()) != 0;
	#endif
}



/* 在持有监听锁时记录回调启动，并返回待执行过程。 */
static xcancelproc __xrtCancelWatchStart(xcancelwatch* pWatch, ptr* ppData)
{
	if (
		pWatch->Destroying || pWatch->OwnershipCleared || !pWatch->Armed ||
		(__xrtCancelFlagLoad(&pWatch->Triggered) == 0) ||
		pWatch->CallbackStarted
	) {
		return NULL;
	}
	pWatch->CallbackStarted = true;
	pWatch->CallbackActive = true;
	pWatch->CallbackThreadValid = true;
	#if defined(_WIN32) || defined(_WIN64)
		pWatch->CallbackThread = GetCurrentThreadId();
	#else
		pWatch->CallbackThread = pthread_self();
	#endif
	*ppData = pWatch->Data;
	return pWatch->Proc;
}



/* 执行回调并在返回后唤醒注销方或完成回调内延迟回收。 */
static void __xrtCancelWatchRun(
	xcancelwatch* pWatch,
	xcancelproc pProc,
	ptr pData
)
{
	bool bRelease;
	xrtownershipscope Mutation = {0}, Callback = {0};

	if (pWatch->OwnershipPolicy == NULL && !xrtOwnershipMutationBegin(&Callback)) abort();
	pProc(pData);
	if (pWatch->OwnershipPolicy == NULL && !xrtOwnershipScopeEnd(&Callback)) abort();
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	(void)xrtMutexLock(&pWatch->Lock);
	pWatch->CallbackActive = false;
	pWatch->CallbackThreadValid = false;
	bRelease = pWatch->DeferredRelease;
	pWatch->DeferredRelease = false;
	(void)xrtCondBroadcast(&pWatch->Idle);
	(void)xrtMutexUnlock(&pWatch->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if ( bRelease ) {
		__xrtCancelWatchRelease(pWatch);
	}
}



/* 标记监听已触发，并在监听完成装配后同步执行一次回调。 */
static void __xrtCancelWatchNotify(xcancelwatch* pWatch)
{
	xcancelproc pProc = NULL;
	ptr pData = NULL;
	xrtownershipscope Mutation = {0};

	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	(void)xrtMutexLock(&pWatch->Lock);
	if ( !pWatch->Destroying && (__xrtCancelFlagLoad(&pWatch->Triggered) == 0) ) {
		(void)__xrtAtomicRefCompareExchange(&pWatch->Triggered, 1, 0);
		pProc = __xrtCancelWatchStart(pWatch, &pData);
	}
	(void)xrtMutexUnlock(&pWatch->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if ( pProc != NULL ) {
		__xrtCancelWatchRun(pWatch, pProc, pData);
	}
}



/* 创建一个独立的取消令牌。 */
static xcancel* __xrtOwnershipBody_CancelCreate(void)
{
	xcancel* pCancel = (xcancel*)xrtMalloc(sizeof(xcancel));

	if ( pCancel == NULL ) {
		return NULL;
	}
	memset(pCancel, 0, sizeof(xcancel));
	pCancel->RefCount = 1;
	if ( !xrtMutexInit(&pCancel->Lock) ) {
		xrtFree(pCancel);
		return NULL;
	}
	return pCancel;
}

XRT_API xcancel* xrtCancelCreate(void)
{
	XRT_OWNERSHIP_MUTATION_RETURN(xcancel*, NULL, __xrtOwnershipBody_CancelCreate());
}



/* 创建一个继承不可变父链的子取消令牌。 */
static xcancel* __xrtOwnershipBody_CancelChild(xcancel* pParent)
{
	xcancel* pCancel = xrtCancelCreate();

	if ( pCancel == NULL ) {
		return NULL;
	}
	if ( pParent != NULL ) {
		pCancel->Parent = xrtCancelRef(pParent);
		if ( pCancel->Parent == NULL ) {
			xrtCancelDestroy(pCancel);
			return NULL;
		}
	}
	return pCancel;
}

XRT_API xcancel* xrtCancelChild(xcancel* pParent)
{
	XRT_OWNERSHIP_MUTATION_RETURN(xcancel*, NULL, __xrtOwnershipBody_CancelChild(pParent));
}



/* 增加取消令牌引用。 */
static xcancel* __xrtOwnershipBody_CancelRef(xcancel* pCancel)
{
	if ( (pCancel == NULL) || pCancel->OwnershipCleared || (xrtRefRetain(&pCancel->RefCount) < 0) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	return pCancel;
}

XRT_API xcancel* xrtCancelRef(xcancel* pCancel)
{
	XRT_OWNERSHIP_MUTATION_RETURN(xcancel*, NULL, __xrtOwnershipBody_CancelRef(pCancel));
}



/* 释放取消令牌引用，并顺着唯一父引用迭代回收。 */
static void __xrtOwnershipBody_CancelDestroy(xcancel* pCancel)
{
	while ( (pCancel != NULL) && (xrtRefRelease(&pCancel->RefCount) == 0) ) {
		xcancel* pParent = pCancel->Parent;

		(void)xrtMutexUnit(&pCancel->Lock);
		xrtFree(pCancel);
		pCancel = pParent;
	}
}

XRT_API void xrtCancelDestroy(xcancel* pCancel)
{
	XRT_OWNERSHIP_MUTATION_RETURN_VOID(__xrtOwnershipBody_CancelDestroy(pCancel));
}



/* 首次请求取消并在令牌锁外通知全部监听。 */
XRT_API bool xrtCancelRequest(xcancel* pCancel)
{
	xcancelnode* pList;
	xcancelnode* pNode;
	xrtownershipscope Mutation = {0};

	if ( pCancel == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if (!xrtOwnershipMutationBegin(&Mutation)) return false;
	if (pCancel->OwnershipCleared) {
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtErrorSetInvalidState(); return false;
	}
	(void)xrtMutexLock(&pCancel->Lock);
	if ( __xrtCancelFlagLoad(&pCancel->Requested) > 0 ) {
		(void)xrtMutexUnlock(&pCancel->Lock);
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		return false;
	}
	if (xrtRefRetain(&pCancel->RefCount) < 0) abort();
	__xrtCancelPublish(pCancel);
	pList = pCancel->WatchHead;
	/* 无监听时直接在当前作用域归还请求引用。 */
	if ( pList == NULL ) goto Finish;
	++pCancel->ActiveRequests;
	pCancel->WatchHead = NULL;
	for ( pNode = pList; pNode != NULL; pNode = pNode->Next ) {
		pNode->Link = NULL;
		(void)xrtRefRetain(&pNode->Watch->RefCount);
		(void)xrtMutexLock(&pNode->Watch->Lock);
		++pNode->Watch->Dispatching;
		(void)xrtMutexUnlock(&pNode->Watch->Lock);
	}
	(void)xrtMutexUnlock(&pCancel->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();

	while ( pList != NULL ) {
		if (!xrtOwnershipMutationBegin(&Mutation)) abort();
		pNode = pList;
		pList = pNode->Next;
		pNode->Next = NULL;
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtCancelWatchNotify(pNode->Watch);
		if (!xrtOwnershipMutationBegin(&Mutation)) abort();
		(void)xrtMutexLock(&pNode->Watch->Lock);
		if (!pNode->Watch->Dispatching) abort();
		--pNode->Watch->Dispatching;
		(void)xrtMutexUnlock(&pNode->Watch->Lock);
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtCancelWatchRelease(pNode->Watch);
	}
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	(void)xrtMutexLock(&pCancel->Lock);
	--pCancel->ActiveRequests;
Finish:
	(void)xrtMutexUnlock(&pCancel->Lock);
	__xrtOwnershipBody_CancelDestroy(pCancel);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return true;
}



/* 查询令牌及其不可变父链是否已取消。 */
XRT_API bool xrtCancelRequested(const xcancel* pCancel)
{
	while ( pCancel != NULL ) {
		if ( __xrtCancelFlagLoad(&pCancel->Requested) > 0 ) {
			return true;
		}
		pCancel = pCancel->Parent;
	}
	return false;
}



/* 为令牌及其全部祖先一次性装配监听节点。 */
static xcancelwatch* __xrtOwnershipBody_CancelWatch(
	xcancel* pCancel,
	xcancelproc pProc,
	ptr pData, const xcancelwatchownershipv1* pPolicy
)
{
	xcancelwatch* pWatch;
	xcancel* pCurrent;
	uint32 iCount = 0;
	size_t iBytes;

	if ( (pCancel == NULL) || (pProc == NULL) ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	pCancel = xrtCancelRef(pCancel);
	if ( pCancel == NULL ) {
		return NULL;
	}
	for ( pCurrent = pCancel; pCurrent != NULL; pCurrent = pCurrent->Parent ) {
		if ( iCount == UINT32_MAX ) {
			xrtCancelDestroy(pCancel);
			__xrtErrorSetSizeOverflow();
			return NULL;
		}
		iCount++;
	}
	#if SIZE_MAX <= UINT32_MAX
		if (
			(size_t)iCount >
			((SIZE_MAX - offsetof(xcancelwatch, Nodes)) / sizeof(xcancelnode))
		) {
			xrtCancelDestroy(pCancel);
			__xrtErrorSetSizeOverflow();
			return NULL;
		}
	#endif
	iBytes = offsetof(xcancelwatch, Nodes) + ((size_t)iCount * sizeof(xcancelnode));
	pWatch = (xcancelwatch*)xrtMalloc(iBytes);
	if ( pWatch == NULL ) {
		xrtCancelDestroy(pCancel);
		return NULL;
	}
	memset(pWatch, 0, iBytes);
	pWatch->RefCount = 1;
	pWatch->Cancel = pCancel;
	pWatch->Proc = pProc;
	pWatch->Data = pData;
	pWatch->OwnershipPolicy = pPolicy;
	pWatch->NodeCount = iCount;
	if ( !xrtMutexInit(&pWatch->Lock) ) {
		xrtFree(pWatch);
		xrtCancelDestroy(pCancel);
		return NULL;
	}
	if ( !xrtCondInit(&pWatch->Idle) ) {
		(void)xrtMutexUnit(&pWatch->Lock);
		xrtFree(pWatch);
		xrtCancelDestroy(pCancel);
		return NULL;
	}

	pCurrent = pCancel;
	for ( uint32 i = 0; i < iCount; i++, pCurrent = pCurrent->Parent ) {
		xcancelnode* pNode = &pWatch->Nodes[i];

		pNode->Watch = pWatch;
		pNode->Cancel = pCurrent;
		(void)xrtMutexLock(&pCurrent->Lock);
		if ( __xrtCancelFlagLoad(&pCurrent->Requested) > 0 ) {
			(void)__xrtAtomicRefCompareExchange(&pWatch->Triggered, 1, 0);
		} else {
			pNode->Next = pCurrent->WatchHead;
			if ( pNode->Next ) pNode->Next->Link = &pNode->Next;
			pNode->Link = &pCurrent->WatchHead;
			pCurrent->WatchHead = pNode;
		}
		(void)xrtMutexUnlock(&pCurrent->Lock);
	}

	return pWatch;
}

static xcancelwatch* __xrtCancelWatchCreate(xcancel* pCancel, xcancelproc pProc,
	ptr pData, const xcancelwatchownershipv1* pPolicy)
{
	xrtownershipscope Mutation = {0}; xcancelwatch* pWatch;
	xcancelproc pStart = NULL; ptr pStartData = NULL;
	if (!xrtOwnershipMutationBegin(&Mutation)) return NULL;
	pWatch = __xrtOwnershipBody_CancelWatch(pCancel, pProc, pData, pPolicy);
	if (pWatch != NULL) {
		(void)xrtMutexLock(&pWatch->Lock);
		pWatch->Armed = true; pStart = __xrtCancelWatchStart(pWatch, &pStartData);
		(void)xrtMutexUnlock(&pWatch->Lock);
	}
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if (pStart != NULL) __xrtCancelWatchRun(pWatch, pStart, pStartData);
	return pWatch;
}

XRT_API xcancelwatch* xrtCancelWatch(
	xcancel* pCancel,
	xcancelproc pProc,
	ptr pData
)
{
	return __xrtCancelWatchCreate(pCancel, pProc, pData, NULL);
}

XRT_API xcancelwatch* xrtCancelWatchOwnedV1(xcancel* pCancel, ptr pData,
	const xcancelwatchownershipv1* pPolicy)
{
	if (pData == NULL || pPolicy == NULL || pPolicy->size != sizeof(*pPolicy) ||
		pPolicy->Notify == NULL || pPolicy->Drop == NULL || pPolicy->Ops == NULL ||
		pPolicy->Ops->Count == NULL || pPolicy->Ops->Trace == NULL) {
		__xrtErrorSetInvalidArgument(); return NULL;
	}
	return __xrtCancelWatchCreate(pCancel, pPolicy->Notify, pData, pPolicy);
}



/* 查询监听是否已经命中取消。 */
XRT_API bool xrtCancelTriggered(const xcancelwatch* pWatch)
{
	if ( pWatch == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	return __xrtCancelFlagLoad(&pWatch->Triggered) != 0;
}



/* 从一个令牌链表中移除仍然挂接的监听节点。 */
static void __xrtCancelUnlinkNode(xcancelnode* pNode)
{
	xcancel* pCancel = pNode->Cancel;

	(void)xrtMutexLock(&pCancel->Lock);
	if ( pNode->Link ) {
		*pNode->Link = pNode->Next;
		if ( pNode->Next ) pNode->Next->Link = pNode->Link;
		pNode->Next = NULL;
		pNode->Link = NULL;
	}
	(void)xrtMutexUnlock(&pCancel->Lock);
}



/* 注销监听，并针对回调自身注销采用返回后延迟回收。 */
static bool __xrtCancelUnwatchChecked(xcancelwatch* pWatch)
{
	bool bSelf, bFirst, bDone;
	xrtownershipscope Mutation = {0};

	if ( pWatch == NULL ) {
		return true;
	}
	if (!xrtOwnershipMutationBegin(&Mutation)) return false;
	if ( xrtRefRetain(&pWatch->RefCount) < 0 ) {
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtErrorSetInvalidArgument();
		return false;
	}
	(void)xrtMutexLock(&pWatch->Lock);
	bFirst = !pWatch->Destroying;
	pWatch->Destroying = true;
	(void)xrtMutexUnlock(&pWatch->Lock);

	for ( uint32 i = 0; bFirst && i < pWatch->NodeCount; i++ ) {
		__xrtCancelUnlinkNode(&pWatch->Nodes[i]);
	}

	(void)xrtMutexLock(&pWatch->Lock);
	if (bFirst) pWatch->UnwatchDone = true;
	bSelf = pWatch->CallbackActive && __xrtCancelWatchIsCallbackThread(pWatch);
	/* Destroying 已禁止启动新回调。首次注销持有注册引用和临时引用，
	 * 无活动回调时可在当前作用域归还一个引用，无需再次加锁等待。 */
	if ( bFirst && (!pWatch->CallbackActive || bSelf) ) {
		if ( bSelf ) pWatch->DeferredRelease = true;
		else if ( xrtRefRelease(&pWatch->RefCount) < 1 ) abort();
		(void)xrtMutexUnlock(&pWatch->Lock);
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		__xrtCancelWatchRelease(pWatch);
		return true;
	}
	(void)xrtMutexUnlock(&pWatch->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	/* No scope owned by this API is held while another callback is awaited. */
	(void)xrtMutexLock(&pWatch->Lock);
	while ( pWatch->CallbackActive && !bSelf ) {
		(void)xrtCondWait(&pWatch->Idle, &pWatch->Lock);
	}
	bDone = pWatch->UnwatchDone;
	(void)xrtMutexUnlock(&pWatch->Lock);
	__xrtCancelWatchRelease(pWatch);
	if (bFirst) __xrtCancelWatchRelease(pWatch);
	return bDone;
}

XRT_API bool xrtCancelUnwatchChecked(xcancelwatch* pWatch)
{ return __xrtCancelUnwatchChecked(pWatch); }
XRT_API void xrtCancelUnwatch(xcancelwatch* pWatch)
{ (void)__xrtCancelUnwatchChecked(pWatch); }

/* Policy admission is deliberately separate from trace. Observers are not
 * strong token slots: only their actual owners may make the Watch reachable. */
static bool __xrtCancelWatchPolicyKnown(const xcancelwatch* pWatch,
	const xcancelwatchownershipv1* const* pPolicies, size_t iPolicyCount)
{
	const xcancelwatchownershipv1* pPolicy = pWatch->OwnershipPolicy;
	bool bKnown = false;
	for (size_t i = 0; i < iPolicyCount; ++i)
		if (pPolicies[i] != NULL && pPolicies[i] == pPolicy) { bKnown = true; break; }
	return bKnown && pPolicy->size == sizeof(*pPolicy) && pPolicy->Notify == pWatch->Proc &&
		pPolicy->Drop != NULL && pPolicy->Ops != NULL && pPolicy->Ops->Count != NULL &&
		pPolicy->Ops->Trace != NULL && pWatch->Data != NULL;
}
static bool __xrtCancelWatchAdapterHold(const void* pData)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData; xrtownershipscope Mutation = {0}; bool bHeld;
	if (!xrtOwnershipMutationBegin(&Mutation)) return false;
	bHeld = !pWatch->OwnershipCleared && xrtRefRetain(&pWatch->RefCount) > 0;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return bHeld;
}
static void __xrtCancelWatchAdapterDrop(const void* pData)
{ __xrtCancelWatchRelease((xcancelwatch*)pData); }
static bool __xrtCancelWatchAdapterClaim(const void* pData, const void* pToken)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData;
	if (!pToken || !__xrtCancelWatchStable(pWatch) ||
		(pWatch->OwnershipClaim && pWatch->OwnershipClaim != pToken)) return false;
	pWatch->OwnershipClaim = pToken; return true;
}
static void __xrtCancelWatchAdapterRestore(const void* pData, const void* pToken)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData;
	if (!pToken || pWatch->OwnershipClaim != pToken || pWatch->OwnershipCleared) abort();
	pWatch->OwnershipClaim = NULL;
}
static bool __xrtCancelWatchPrepared(const void* pData)
{
	const xcancelwatch* pWatch = pData;
	return pWatch->Destroying && pWatch->UnwatchDone && !pWatch->CallbackActive &&
		!pWatch->Dispatching && !pWatch->DeferredRelease;
}
static xrtownershipprepareresult __xrtCancelWatchPrepare(const void* pData, const void* pToken)
{
	const xcancelwatch* pWatch = pData; bool bReady; xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return XRT_OWNERSHIP_PREPARE_BUSY;
	if (!pToken || pWatch->OwnershipClaim != pToken || pWatch->OwnershipCleared) abort();
	(void)xrtMutexLock((xmutex*)&pWatch->Lock); bReady = __xrtCancelWatchPrepared(pData);
	(void)xrtMutexUnlock((xmutex*)&pWatch->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return bReady ? XRT_OWNERSHIP_PREPARE_READY : XRT_OWNERSHIP_PREPARE_BUSY;
}
static void __xrtCancelWatchAdapterClear(const void* pData, const void* pToken)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData;
	if (!pToken || pWatch->OwnershipClaim != pToken || pWatch->OwnershipCleared || !__xrtCancelWatchPrepared(pData)) abort();
	pWatch->OwnershipCleared = true;
}
static bool __xrtCancelWatchAdapterFinish(const void* pData, const void* pToken)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData; ptr pOwned; xcancel* pCancel;
	const xcancelwatchownershipv1* pPolicy; xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	if (!pToken || pWatch->OwnershipClaim != pToken || !pWatch->OwnershipCleared || !__xrtCancelWatchPrepared(pData)) abort();
	pOwned = pWatch->Data; pPolicy = pWatch->OwnershipPolicy; pCancel = pWatch->Cancel;
	pWatch->Data = NULL; pWatch->Cancel = NULL;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if (pOwned != NULL) {
		xerror* pPrevious = xrtTakeError(); pPolicy->Drop(pOwned);
		__xrtErrorRestoreOwned(pPrevious);
	}
	xrtCancelDestroy(pCancel); return true;
}
XRT_API const xrtownershipadapterv1* xrtCancelWatchOwnershipAdapterV1(xrtownershipref Reference,
	const xcancelwatchownershipv1* const* pPolicies, size_t iPolicyCount,
	const xrtownershippreparationv1** ppPreparation)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtCancelWatchAdapterHold,
		__xrtCancelWatchAdapterDrop, __xrtCancelWatchAdapterClaim, __xrtCancelWatchAdapterRestore,
		NULL, __xrtCancelWatchAdapterClear, __xrtCancelWatchAdapterFinish};
	static const xrtownershippreparationv1 Preparation = {sizeof(Preparation), &Adapter,
		__xrtCancelWatchPrepared, __xrtCancelWatchPrepare};
	const xcancelwatch* pWatch;
	if (Reference.Ops != &__xrtCancelWatchOwnershipOps || !Reference.Data || !ppPreparation ||
		(iPolicyCount && !pPolicies)) return NULL;
	pWatch = Reference.Data;
	if (!__xrtCancelWatchStable(pWatch) || __xrtAtomicRefLoad(&pWatch->RefCount) <= 0 ||
		!__xrtCancelWatchPolicyKnown(pWatch, pPolicies, iPolicyCount)) return NULL;
	*ppPreparation = &Preparation; return &Adapter;
}

static bool __xrtCancelAdapterClaimV2(const void* pData, const void* pToken)
{
	xcancel* pCancel = (xcancel*)pData;
	if (!pToken || pCancel->OwnershipCleared || pCancel->ActiveRequests ||
		(pCancel->OwnershipClaim && pCancel->OwnershipClaim != pToken)) return false;
	pCancel->OwnershipClaim = pToken; return true;
}
static void __xrtCancelAdapterRestoreV2(const void* pData, const void* pToken)
{
	xcancel* pCancel = (xcancel*)pData;
	if (!pToken || pCancel->OwnershipClaim != pToken || pCancel->OwnershipCleared) abort();
	pCancel->OwnershipClaim = NULL;
}
static bool __xrtCancelPreparedV2(const void* pData)
{
	const xcancel* pCancel = pData;
	return pCancel->WatchHead == NULL && !pCancel->ActiveRequests;
}
static xrtownershipprepareresult __xrtCancelPrepareV2(const void* pData, const void* pToken)
{
	const xcancel* pCancel = pData; bool bReady; xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return XRT_OWNERSHIP_PREPARE_BUSY;
	if (!pToken || pCancel->OwnershipClaim != pToken || pCancel->OwnershipCleared) abort();
	(void)xrtMutexLock((xmutex*)&pCancel->Lock); bReady = __xrtCancelPreparedV2(pData);
	(void)xrtMutexUnlock((xmutex*)&pCancel->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	return bReady ? XRT_OWNERSHIP_PREPARE_READY : XRT_OWNERSHIP_PREPARE_BUSY;
}
static void __xrtCancelAdapterClearV2(const void* pData, const void* pToken)
{
	xcancel* pCancel = (xcancel*)pData;
	if (!pToken || pCancel->OwnershipClaim != pToken || pCancel->OwnershipCleared || !__xrtCancelPreparedV2(pData)) abort();
	pCancel->OwnershipCleared = true;
}
static bool __xrtCancelAdapterFinishV2(const void* pData, const void* pToken)
{
	xcancel* pCancel = (xcancel*)pData; xcancel* pParent; xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) abort();
	if (!pToken || pCancel->OwnershipClaim != pToken || !pCancel->OwnershipCleared) abort();
	pParent = pCancel->Parent; pCancel->Parent = NULL;
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	xrtCancelDestroy(pParent); return true;
}
XRT_API const xrtownershipadapterv1* xrtCancelOwnershipAdapterV2(xrtownershipref Reference,
	const xcancelwatchownershipv1* const* pPolicies, size_t iPolicyCount,
	const xrtownershippreparationv1** ppPreparation)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtCancelAdapterHold,
		__xrtCancelAdapterDrop, __xrtCancelAdapterClaimV2, __xrtCancelAdapterRestoreV2,
		NULL, __xrtCancelAdapterClearV2, __xrtCancelAdapterFinishV2};
	static const xrtownershippreparationv1 Preparation = {sizeof(Preparation), &Adapter,
		__xrtCancelPreparedV2, __xrtCancelPrepareV2};
	const xcancel* pCancel;
	if (Reference.Ops != &__xrtCancelOwnershipOps || !Reference.Data || !ppPreparation ||
		(iPolicyCount && !pPolicies)) return NULL;
	pCancel = Reference.Data;
	if (pCancel->OwnershipCleared || pCancel->ActiveRequests || __xrtAtomicRefLoad(&pCancel->RefCount) <= 0) return NULL;
	for (const xcancelnode* pNode = pCancel->WatchHead; pNode; pNode = pNode->Next) {
		if (!pNode->Link || pNode->Cancel != pCancel || !__xrtCancelWatchStable(pNode->Watch) ||
			pNode->Watch->Destroying || !__xrtCancelWatchPolicyKnown(pNode->Watch, pPolicies, iPolicyCount)) return NULL;
	}
	*ppPreparation = &Preparation; return &Adapter;
}

/* A retired owner keeps its registration and all physical slots until its
 * own Finish consumes Unwatch. Disabling notification under the same freeze
 * closes the gap between global Clear and that eventual owner duty. */
static void __xrtCancelWatchClearV2(const void* pData, const void* pToken)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData;
	if (!pToken || pWatch->OwnershipClaim != pToken || !__xrtCancelWatchStable(pWatch)) abort();
	pWatch->OwnershipCleared = true;
}
static xrtownershipfinishresult __xrtCancelWatchFinishV2(const void* pData, const void* pToken)
{
	xcancelwatch* pWatch = (xcancelwatch*)pData; bool bReady;
	xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return XRT_OWNERSHIP_FINISH_BUSY;
	if (!pToken || pWatch->OwnershipClaim != pToken || !pWatch->OwnershipCleared) abort();
	(void)xrtMutexLock(&pWatch->Lock);
	bReady = __xrtCancelWatchPrepared(pData);
	(void)xrtMutexUnlock(&pWatch->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	if (!bReady) return XRT_OWNERSHIP_FINISH_BUSY;
	/* UnwatchDone is published after every list unlink. With no dispatch or
	 * callback left, readiness cannot regress; the collector serializes Step. */
	return __xrtCancelWatchAdapterFinish(pData, pToken)
		? XRT_OWNERSHIP_FINISH_READY : XRT_OWNERSHIP_FINISH_FAILED;
}
static bool __xrtCancelWatchFinishV2Bool(const void* pData, const void* pToken)
{ return __xrtCancelWatchFinishV2(pData, pToken) == XRT_OWNERSHIP_FINISH_READY; }
XRT_API const xrtownershipadapterv1* xrtCancelWatchOwnershipAdapterV2(xrtownershipref Reference,
	const xcancelwatchownershipv1* const* pPolicies, size_t iPolicyCount,
	const xrtownershipfinishv1** ppCompletion)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtCancelWatchAdapterHold,
		__xrtCancelWatchAdapterDrop, __xrtCancelWatchAdapterClaim, __xrtCancelWatchAdapterRestore,
		NULL, __xrtCancelWatchClearV2, __xrtCancelWatchFinishV2Bool};
	static const xrtownershipfinishv1 Completion = {sizeof(Completion), &Adapter, __xrtCancelWatchFinishV2};
	const xcancelwatch* pWatch;
	if (Reference.Ops != &__xrtCancelWatchOwnershipOps || !Reference.Data || !ppCompletion ||
		(iPolicyCount && !pPolicies)) return NULL;
	pWatch = Reference.Data;
	if (!__xrtCancelWatchStable(pWatch) || __xrtAtomicRefLoad(&pWatch->RefCount) <= 0 ||
		!__xrtCancelWatchPolicyKnown(pWatch, pPolicies, iPolicyCount)) return NULL;
	*ppCompletion = &Completion; return &Adapter;
}
static void __xrtCancelClearV3(const void* pData, const void* pToken)
{
	xcancel* pCancel = (xcancel*)pData;
	if (!pToken || pCancel->OwnershipClaim != pToken || pCancel->OwnershipCleared || pCancel->ActiveRequests) abort();
	pCancel->OwnershipCleared = true;
}
static xrtownershipfinishresult __xrtCancelFinishV3(const void* pData, const void* pToken)
{
	xcancel* pCancel = (xcancel*)pData; xcancel* pParent; xrtownershipscope Mutation = {0};
	if (!xrtOwnershipMutationBegin(&Mutation)) return XRT_OWNERSHIP_FINISH_BUSY;
	if (!pToken || pCancel->OwnershipClaim != pToken || !pCancel->OwnershipCleared) abort();
	(void)xrtMutexLock(&pCancel->Lock);
	if (pCancel->WatchHead || pCancel->ActiveRequests) {
		(void)xrtMutexUnlock(&pCancel->Lock);
		if (!xrtOwnershipScopeEnd(&Mutation)) abort();
		return XRT_OWNERSHIP_FINISH_BUSY;
	}
	pParent = pCancel->Parent; pCancel->Parent = NULL;
	(void)xrtMutexUnlock(&pCancel->Lock);
	if (!xrtOwnershipScopeEnd(&Mutation)) abort();
	xrtCancelDestroy(pParent); return XRT_OWNERSHIP_FINISH_READY;
}
static bool __xrtCancelFinishV3Bool(const void* pData, const void* pToken)
{ return __xrtCancelFinishV3(pData, pToken) == XRT_OWNERSHIP_FINISH_READY; }
XRT_API const xrtownershipadapterv1* xrtCancelOwnershipAdapterV3(xrtownershipref Reference,
	const xcancelwatchownershipv1* const* pPolicies, size_t iPolicyCount,
	const xrtownershipfinishv1** ppCompletion)
{
	static const xrtownershipadapterv1 Adapter = {sizeof(Adapter), __xrtCancelAdapterHold,
		__xrtCancelAdapterDrop, __xrtCancelAdapterClaimV2, __xrtCancelAdapterRestoreV2,
		NULL, __xrtCancelClearV3, __xrtCancelFinishV3Bool};
	static const xrtownershipfinishv1 Completion = {sizeof(Completion), &Adapter, __xrtCancelFinishV3};
	const xcancel* pCancel;
	if (Reference.Ops != &__xrtCancelOwnershipOps || !Reference.Data || !ppCompletion ||
		(iPolicyCount && !pPolicies)) return NULL;
	pCancel = Reference.Data;
	if (pCancel->OwnershipCleared || pCancel->ActiveRequests || __xrtAtomicRefLoad(&pCancel->RefCount) <= 0) return NULL;
	for (const xcancelnode* pNode = pCancel->WatchHead; pNode; pNode = pNode->Next) {
		if (!pNode->Link || pNode->Cancel != pCancel || !__xrtCancelWatchStable(pNode->Watch) ||
			pNode->Watch->Destroying || !__xrtCancelWatchPolicyKnown(pNode->Watch, pPolicies, iPolicyCount)) return NULL;
	}
	*ppCompletion = &Completion; return &Adapter;
}

#undef __xrtCancelPublish
#undef __xrtCancelFlagLoad
#endif
