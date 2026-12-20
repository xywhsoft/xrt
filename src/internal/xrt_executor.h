#ifndef XRT_INTERNAL_EXECUTOR_H
#define XRT_INTERNAL_EXECUTOR_H

#include "xrt_temp.h"

#if defined(XRT_FEATURE_EXECUTOR)

typedef struct xrt_executor_worker xrt_executor_worker;

/* 最高位关闭受理，低位记录仍会访问执行器的提交。只有单独的关闭位表示提交已收口。 */
#define XRT_EXECUTOR_CLOSED UINT32_C(0x80000000)
#define XRT_EXECUTOR_SUBMIT_COUNT (XRT_EXECUTOR_CLOSED - 1u)

/* Slots stay inside the containing allocation. The queue/worker transfers ONE
 * reference. Pending work keeps the shell alive through Proc and Drop. A collector
 * pin transfers that reference to References until the slot is recycled. */
typedef struct xrt_executor_job {
	struct xrt_executor_job* Previous;
	struct xrt_executor_job* Next;
	xrt_executor_worker* Owner;
	xexecutorproc Proc;
	ptr Data;
	xexecutorfreeproc Destroy;
	ptr DestroyContext;
	const xexecutordataownershipv1* DataPolicy;
	const void* OwnershipClaim;
	volatile int32 RefCount;
	bool Active;
	bool Finished;
	bool OwnershipCleared;
	bool ShellPin;
} xrt_executor_job;

struct xrt_executor_worker {
	xrt_spinlock Lock;
	uint32 Queued; /* 创建时验证每个队列的容量不超过 UINT32_MAX。 */
	xrt_executor_job* Free;
	xrt_executor_job* Head;
	xrt_executor_job* Tail;
	size_t FreeCount;
	xexecutor* Executor;
	xthread* Thread;
	uint32 Index;
	bool Parked;
	bool Exited;
};

/* A stack-only record for cancellation cleanup on a non-worker thread. Native
 * callback reentry can submit but must not wait for or destroy its own tail. */
typedef struct xrt_executor_callback {
	struct xrt_executor_callback* Next;
	uint64 Thread;
} xrt_executor_callback;

struct xexecutor {
	xmutex SleepLock;
	xmutex OwnershipLock;
	xcond Work;
	xcond Idle;
	xrt_executor_worker* Workers;
	xrt_executor_job* Jobs;
	uint32 ThreadCount;
	uint32 StartedThreads;
	size_t QueueLimit;
	size_t StackSize;
	size_t SlotCount;
	xatomic32 Cancelling;
	xatomic32 Shutdown;
	xatomic32 Submitters;
	xatomic32 Sleepers;
	/* 高 32 位为累计出队数的低 32 位，低 32 位为运行数（含取消清理）。 */
	xatomic64 Load;
	xatomic64 NextWorker;
	xatomic64 Submitted;
	xatomic64 Stolen;
	uint64 Cancelled; /* 与清理完成时的 Load 一同由 SleepLock 保护。 */
	xatomic64 Rejected;
	/* 未被固定的槽位由未完成任务数保活，首次固定时转为显式引用。 */
	size_t References;
	size_t Entries;
	xrt_executor_callback* Callbacks;
	ptr ExitData;
	const xexecutorworkerexitownershipv1* ExitPolicy;
	xatomic32 ExitedWorkers;
	const void* OwnershipClaim;
	bool Initialized;
	bool OwnerHeld;
	bool Destroying;
	bool Joining;
	bool Joined;
	bool Retiring;
	bool Retired;
	bool OwnershipCleared;
};

/* 在队列锁内摘下本地队尾或被窃取的队首，交给当前工作线程。 */
static inline xrt_executor_job* __xrtExecutorPopLocked(xrt_executor_worker* pQueue, bool bLocal)
{
	xrt_executor_job* pJob = bLocal ? pQueue->Tail : pQueue->Head;
	if (!pJob) return NULL;
	if (pJob->Active || pJob->Finished || __xrtAtomicRefLoad(&pJob->RefCount) <= 0) abort();
	if (pJob->Previous) pJob->Previous->Next = pJob->Next;
	else pQueue->Head = pJob->Next;
	if (pJob->Next) pJob->Next->Previous = pJob->Previous;
	else pQueue->Tail = pJob->Previous;
	pJob->Previous = NULL;
	pJob->Next = NULL;
	pJob->Active = true;
	--pQueue->Queued;
	return pJob;
}

/* 总排队容量加线程数不超过 UINT32_MAX。即使出队数回绕，差值仍是实际排队数。 */
static inline uint32 __xrtExecutorQueued(uint64 iSubmitted, uint64 iLoad)
{
	return (uint32)iSubmitted - (uint32)(iLoad >> 32);
}

void __xrtExecutorMutationBegin(xrtownershipscope* pScope);
void __xrtExecutorMutationEnd(xrtownershipscope* pScope);
void __xrtExecutorOwnershipBegin(xexecutor* pExecutor, xrtownershipscope* pScope);
void __xrtExecutorOwnershipEnd(xexecutor* pExecutor, xrtownershipscope* pScope);
bool __xrtExecutorTryEnterInMutation(xexecutor* pExecutor, bool bTerminal);
bool __xrtExecutorEnter(xexecutor* pExecutor, bool bTerminal);
void __xrtExecutorLeave(xexecutor* pExecutor);
void __xrtExecutorRelease(const void* pData);
xrt_executor_job* __xrtExecutorJobReleaseInMutation(xrt_executor_job* pJob, xrt_executor_worker* pWorker);
xrtownershipref __xrtExecutorJobOwnership(const xrt_executor_job* pJob);
bool __xrtExecutorIdle(const xexecutor* pExecutor);
void __xrtExecutorWake(xexecutor* pExecutor, bool bBatch);
bool __xrtExecutorRetire(xexecutor* pExecutor, size_t iEntries);

#endif
#endif
