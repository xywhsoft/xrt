#include "../internal/xrt_internal.h"

/* One collective freeze domain per linked XRT instance; ordinary admission is
 * sharded by native thread, without TLS, allocation or a thread registry.
 * Locks/counts in different lanes occupy separate cache lines. All freezers
 * start at lane zero and acquire lanes in order. No allocation, trace, user
 * callback, object lock or reference operation runs under an admission lock.
 *
 * Frozen is read under any one lane lock and written under ALL lane locks.
 * Non-queuing freeze admission rolls back every acquired lock on contention
 * or an active mutation; an admitted reader can always enter nested work. */
#if defined(XRT_OWNERSHIP_COMPACT) && XRT_OWNERSHIP_COMPACT
	#define XRT_OWNERSHIP_LANE_BITS 2
#else
	#define XRT_OWNERSHIP_LANE_BITS 6
#endif
enum { XRT_OWNERSHIP_LANES = 1 << XRT_OWNERSHIP_LANE_BITS };
typedef union __xrtownershiplane {
	struct { xrt_spinlock Lock; size_t Mutators; } State;
	unsigned char Padding[128];
} __xrtownershiplane;

#if defined(XRT_INTERNAL_SPIN_PTHREAD)
#define __XRT_OWNERSHIP_LANE_INIT { { XRT_INTERNAL_SPIN_INIT, 0 } }
#define __XRT_OWNERSHIP_LANE_4 __XRT_OWNERSHIP_LANE_INIT, __XRT_OWNERSHIP_LANE_INIT, __XRT_OWNERSHIP_LANE_INIT, __XRT_OWNERSHIP_LANE_INIT
#define __XRT_OWNERSHIP_LANE_16 __XRT_OWNERSHIP_LANE_4, __XRT_OWNERSHIP_LANE_4, __XRT_OWNERSHIP_LANE_4, __XRT_OWNERSHIP_LANE_4
static __xrtownershiplane __xrtOwnershipLanes[XRT_OWNERSHIP_LANES] = {
	#if XRT_OWNERSHIP_LANE_BITS == 2
		__XRT_OWNERSHIP_LANE_4
	#else
		__XRT_OWNERSHIP_LANE_16, __XRT_OWNERSHIP_LANE_16, __XRT_OWNERSHIP_LANE_16, __XRT_OWNERSHIP_LANE_16
	#endif
};
#undef __XRT_OWNERSHIP_LANE_16
#undef __XRT_OWNERSHIP_LANE_4
#undef __XRT_OWNERSHIP_LANE_INIT
#else
static __xrtownershiplane __xrtOwnershipLanes[XRT_OWNERSHIP_LANES];
#endif
static xrtownershipscope* __xrtOwnershipFrozen;

enum {
	XRT_OWNERSHIP_MUTATION = 1,
	XRT_OWNERSHIP_FROZEN = 2,
	XRT_OWNERSHIP_NESTED = 3
};

static __xrtownershiplane* __xrtOwnershipLane(uint64 iThread)
{
	return &__xrtOwnershipLanes[(iThread * UINT64_C(0x9E3779B97F4A7C15)) >> (64 - XRT_OWNERSHIP_LANE_BITS)];
}

static void __xrtOwnershipUnlockLanes(size_t iAcquired)
{
	while (iAcquired != 0) __xrtSpinUnlock(&__xrtOwnershipLanes[--iAcquired].State.Lock);
}

static bool __xrtOwnershipScopeEmpty(const xrtownershipscope* pScope)
{
	return pScope != NULL && pScope->Self == NULL && pScope->Parent == NULL &&
		pScope->Thread == 0 && pScope->Children == 0 && pScope->Mode == 0;
}

static bool __xrtOwnershipScopeInvalid(const xrtownershipscope* pScope)
{
	if (pScope == NULL) __xrtErrorSetInvalidArgument();
	else __xrtErrorSetInvalidState();
	return false;
}

#if defined(_WIN32) || defined(_WIN64)
static SRWLOCK __xrtOwnershipWaitLock = SRWLOCK_INIT;
static CONDITION_VARIABLE __xrtOwnershipThawed = {0};
/* 等待者同时持有等待锁和自己的准入槽时置位。解冻者持有全部槽时取走标志。 */
static bool __xrtOwnershipWaiting;
#endif

static void __xrtOwnershipWaitForThaw(__xrtownershiplane* pLane)
{
	#if defined(_WIN32) || defined(_WIN64)
		/* 不持有准入槽等待系统锁。重新检查冻结，防止错过这段时间内的解冻。 */
		AcquireSRWLockExclusive(&__xrtOwnershipWaitLock);
		__xrtSpinLock(&pLane->State.Lock);
		bool bFrozen = __xrtOwnershipFrozen != NULL;
		if (bFrozen) __xrtOwnershipWaiting = true;
		__xrtSpinUnlock(&pLane->State.Lock);
		if (bFrozen) (void)SleepConditionVariableSRW(&__xrtOwnershipThawed, &__xrtOwnershipWaitLock, INFINITE, 0);
		ReleaseSRWLockExclusive(&__xrtOwnershipWaitLock);
	#else
		(void)pLane;
		(void)sched_yield();
	#endif
}

XRT_API bool xrtOwnershipMutationBegin(xrtownershipscope* pScope)
{
	uint64 iThread; __xrtownershiplane* pLane;
	if (!__xrtOwnershipScopeEmpty(pScope)) return __xrtOwnershipScopeInvalid(pScope);
	iThread = __xrtCurrentThreadId();
	pLane = __xrtOwnershipLane(iThread);
	for (;;) {
		__xrtSpinLock(&pLane->State.Lock);
		if (__xrtOwnershipFrozen == NULL) {
			if (pLane->State.Mutators == SIZE_MAX) {
				__xrtSpinUnlock(&pLane->State.Lock);
				__xrtErrorSetSizeOverflow(); return false;
			}
			++pLane->State.Mutators;
			pScope->Self = pScope; pScope->Thread = iThread;
			pScope->Mode = XRT_OWNERSHIP_MUTATION;
			__xrtSpinUnlock(&pLane->State.Lock); return true;
		}
		if (__xrtOwnershipFrozen->Thread == iThread) {
			if (__xrtOwnershipFrozen->Children == SIZE_MAX) {
				__xrtSpinUnlock(&pLane->State.Lock);
				__xrtErrorSetSizeOverflow(); return false;
			}
			++__xrtOwnershipFrozen->Children;
			pScope->Self = pScope; pScope->Parent = __xrtOwnershipFrozen;
			pScope->Thread = iThread; pScope->Mode = XRT_OWNERSHIP_NESTED;
			__xrtSpinUnlock(&pLane->State.Lock); return true;
		}
		__xrtSpinUnlock(&pLane->State.Lock);
		__xrtOwnershipWaitForThaw(pLane);
	}
}

/* 冻结期间才保存调用者的地址，ScopeEnd 负责清除。避免 GCC 内联后误报悬空指针。 */
#if defined(__GNUC__) && (__GNUC__ >= 12) && !defined(__clang__)
__attribute__((noinline))
static void __xrtOwnershipPublishFreeze(xrtownershipscope* pScope)
{
	__xrtOwnershipFrozen = pScope;
}
#else
	#define __xrtOwnershipPublishFreeze(pScope) (__xrtOwnershipFrozen = (pScope))
#endif

XRT_API bool xrtOwnershipFreezeTryBegin(xrtownershipscope* pScope)
{
	size_t iAcquired = 0;
	if (!__xrtOwnershipScopeEmpty(pScope)) return __xrtOwnershipScopeInvalid(pScope);
	/* 所有冻结按相同顺序取得全部槽，持有首槽期间冻结指针不会变化。 */
	if (!__xrtSpinTryLock(&__xrtOwnershipLanes[0].State.Lock)) return false;
	iAcquired = 1;
	if (__xrtOwnershipFrozen || __xrtOwnershipLanes[0].State.Mutators) goto Busy;
	while (iAcquired < XRT_OWNERSHIP_LANES) {
		__xrtownershiplane* pLane = &__xrtOwnershipLanes[iAcquired];
		if (!__xrtSpinTryLock(&pLane->State.Lock)) goto Busy;
		++iAcquired;
		if (pLane->State.Mutators != 0) goto Busy;
	}
	pScope->Self = pScope; pScope->Thread = __xrtCurrentThreadId();
	pScope->Mode = XRT_OWNERSHIP_FROZEN;
	__xrtOwnershipPublishFreeze(pScope);
	__xrtOwnershipUnlockLanes(iAcquired);
	return true;
Busy:
	__xrtOwnershipUnlockLanes(iAcquired);
	return false;
}
#undef __xrtOwnershipPublishFreeze

XRT_API bool xrtOwnershipScopeEnd(xrtownershipscope* pScope)
{
	bool bValid = false; __xrtownershiplane* pLane;
	if (pScope == NULL || pScope->Self != pScope || pScope->Thread != __xrtCurrentThreadId())
		return __xrtOwnershipScopeInvalid(pScope);
	if (pScope->Mode == XRT_OWNERSHIP_FROZEN) {
		size_t i;
		#if defined(_WIN32) || defined(_WIN64)
			bool bWake = false;
		#endif
		for (i = 0; i < XRT_OWNERSHIP_LANES; ++i) __xrtSpinLock(&__xrtOwnershipLanes[i].State.Lock);
		if (pScope->Parent == NULL && pScope->Children == 0 && __xrtOwnershipFrozen == pScope) {
			__xrtOwnershipFrozen = NULL; *pScope = (xrtownershipscope){0}; bValid = true;
			#if defined(_WIN32) || defined(_WIN64)
				bWake = __xrtOwnershipWaiting;
				__xrtOwnershipWaiting = false;
			#endif
		}
		__xrtOwnershipUnlockLanes(XRT_OWNERSHIP_LANES);
		#if defined(_WIN32) || defined(_WIN64)
			if (bWake) {
				AcquireSRWLockExclusive(&__xrtOwnershipWaitLock);
				WakeAllConditionVariable(&__xrtOwnershipThawed);
				ReleaseSRWLockExclusive(&__xrtOwnershipWaitLock);
			}
		#endif
		return bValid ? true : __xrtOwnershipScopeInvalid(pScope);
	}
	pLane = __xrtOwnershipLane(pScope->Thread);
	__xrtSpinLock(&pLane->State.Lock);
	if (pScope->Mode == XRT_OWNERSHIP_MUTATION && pScope->Parent == NULL &&
		pScope->Children == 0 && __xrtOwnershipFrozen == NULL && pLane->State.Mutators != 0) {
		--pLane->State.Mutators; bValid = true;
	} else if (pScope->Mode == XRT_OWNERSHIP_NESTED && pScope->Children == 0 &&
		pScope->Parent == __xrtOwnershipFrozen && __xrtOwnershipFrozen != NULL &&
		__xrtOwnershipFrozen->Children != 0) {
		--__xrtOwnershipFrozen->Children; bValid = true;
	}
	if (bValid) *pScope = (xrtownershipscope){0};
	__xrtSpinUnlock(&pLane->State.Lock);
	return bValid ? true : __xrtOwnershipScopeInvalid(pScope);
}
