#ifndef XRT_INTERNAL_EXECUTOR_H
#define XRT_INTERNAL_EXECUTOR_H

#include "xrt_temp.h"

#if defined(XRT_FEATURE_EXECUTOR)

typedef struct xrt_executor_worker xrt_executor_worker;

/* 最高位关闭受理，低位记录仍会访问执行器的提交。只有单独的关闭位表示提交已收口。 */
#define XRT_EXECUTOR_CLOSED UINT32_C(0x80000000)
#define XRT_EXECUTOR_SUBMIT_COUNT (XRT_EXECUTOR_CLOSED - 1u)

/* Slots stay inside the containing allocation. The queue/worker transfers ONE
 * reference. Outstanding keeps the shell alive until completion. A collector
 * pin moves that one shell reference to References until the slot is recycled. */
typedef struct xrt_executor_job {
	struct xrt_executor_job* Previous;
	struct xrt_executor_job* Next;
	xrt_executor_worker* Owner;
	xexecutorproc Proc;
	ptr Data;
	xexecutorfreeproc Destroy;
	ptr DestroyContext;
	const xexecutordataownershipv1* DataPolicy;
	volatile int32 RefCount;
	const void* OwnershipClaim;
	bool Active;
	bool Finished;
	bool OwnershipCleared;
	bool ShellPin;
} xrt_executor_job;

struct xrt_executor_worker {
	xexecutor* Executor;
	xthread* Thread;
	xrt_spinlock Lock;
	xrt_executor_job* Free;
	xrt_executor_job* Head;
	xrt_executor_job* Tail;
	size_t FreeCount;
	size_t Queued;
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
	xatomic32 Queued;
	xatomic32 Running;
	/* One accepted-work credit, unchanged by queue/worker/cancel-list transfer.
	 * Released only AFTER Proc, Drop and completion statistics are finished. */
	xatomic32 Outstanding;
	xatomic64 NextWorker;
	xatomic64 Submitted;
	xatomic64 Completed;
	xatomic64 Executed;
	xatomic64 Stolen;
	xatomic64 Cancelled;
	xatomic64 Rejected;
	/* 未被固定的槽位由 Outstanding 保活，首次固定时转为显式引用。 */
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

void __xrtExecutorMutationBegin(xrtownershipscope* pScope);
void __xrtExecutorMutationEnd(xrtownershipscope* pScope);
void __xrtExecutorOwnershipBegin(xexecutor* pExecutor, xrtownershipscope* pScope);
void __xrtExecutorOwnershipEnd(xexecutor* pExecutor, xrtownershipscope* pScope);
bool __xrtExecutorTryEnterInMutation(xexecutor* pExecutor, bool bTerminal);
bool __xrtExecutorEnter(xexecutor* pExecutor, bool bTerminal);
void __xrtExecutorLeave(xexecutor* pExecutor);
void __xrtExecutorRelease(const void* pData);
void __xrtExecutorJobReleaseInMutation(xrt_executor_job* pJob);
xrtownershipref __xrtExecutorJobOwnership(const xrt_executor_job* pJob);
bool __xrtExecutorIdle(const xexecutor* pExecutor);
void __xrtExecutorWake(xexecutor* pExecutor, bool bBatch);
bool __xrtExecutorRetire(xexecutor* pExecutor, size_t iEntries);

#endif
#endif
