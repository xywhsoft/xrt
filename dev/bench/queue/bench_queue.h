#ifndef XRT_BENCH_QUEUE_H
#define XRT_BENCH_QUEUE_H

#include "../bench_common.h"

#define XRT_FEATURE_TIME
#define XRT_FEATURE_WAIT
#define XRT_FEATURE_THREAD
#define XRT_FEATURE_ATOMIC
#define XRT_FEATURE_QUEUE
#define XRT_FEATURE_QUEUE_MPSC
#define XRT_FEATURE_QUEUE_MPMC
#define XRT_IMPLEMENTATION
#include "../../../single/xrt.h"



/* 所有线程就绪后统一起跑，创建失败时让已启动的线程直接退出。 */
enum { BENCH_WAITING, BENCH_RUNNING, BENCH_FAILED };
typedef enum { BENCH_SPSC, BENCH_MPSC, BENCH_MPMC } xbenchqueue;

typedef struct {
	xatomic32 Ready;
	xatomic32 State;
} xbenchstart;

typedef struct xbenchjob xbenchjob;
typedef bool (*xbenchwork)(xbenchjob*);

typedef struct {
	xbenchqueue Kind;
	xbenchwork Producer;
	xbenchwork Consumer;
	ptr Data;
	uint64_t* ConsumerCounts;
} xbenchplan;

struct xbenchjob {
	xbenchstart* Start;
	ptr Queue;
	xthread* Thread;
	xbenchwork Run;
	ptr Data;
	uint32 Count;
	uint32 Base;
	uint32 BatchSize;
	ptr* Items;
	uint64 Consumed;
};



/* 只在队列满或空时检查其他线程是否失败。 */
static bool __benchRetry(const xbenchjob* pJob)
{
	if ( xrtAtomic32Load(&pJob->Start->State, XMEMORY_ACQUIRE) != BENCH_RUNNING ) {
		return false;
	}
	xrtThreadYield();
	return true;
}



/* 线程只在就绪后等待起跑，不把创建和批量缓冲分配计入耗时。 */
static int32 __benchWorker(ptr pArg)
{
	xbenchjob* pJob = (xbenchjob*)pArg;
	xbenchstart* pStart = pJob->Start;
	uint32 iState;

	xrtAtomic32FetchAdd(&pStart->Ready, 1u, XMEMORY_RELEASE);
	while ( (iState = xrtAtomic32Load(&pStart->State, XMEMORY_ACQUIRE)) == BENCH_WAITING ) {
		xrtThreadYield();
	}
	if ( iState != BENCH_RUNNING ) return 1;
	if ( pJob->Run(pJob) ) return 0;
	xrtAtomic32Store(&pStart->State, BENCH_FAILED, XMEMORY_RELEASE);
	return 1;
}



/* 等待所有已创建的线程，线程仍可能访问上下文时不能释放其存储。 */
static bool __benchJoin(xbenchjob* pJobs, uint32 iCount)
{
	bool bOk = true;

	for ( uint32 i = 0; i < iCount; i++ ) {
		xthread* pThread = pJobs[i].Thread;

		if ( xrtThreadWait(pThread) != XWAIT_OK ) {
			fprintf(stderr, "queue benchmark thread wait failed\n");
			exit(EXIT_FAILURE);
		}
		if ( xrtThreadExitCode(pThread) != 0 ) bOk = false;
	}
	return bOk;
}



/* 共用准备、起跑和回收路径，计时区内各线程直接调用对应队列接口。 */
static int __benchExecute(
	const xbenchplan* pPlan,
	uint32 iCapacity,
	uint32 iProducers,
	uint32 iConsumers,
	uint32 iCount,
	uint32 iBatchSize,
	uint64_t* pElapsedNs
)
{
	xbenchstart Start = { 0 };
	xbenchtimer Timer;
	xbenchjob* pJobs;
	xbenchqueue Kind = pPlan->Kind;
	ptr pQueue;
	uint32 iTotal;
	uint32 iThreads;
	uint32 iCreated = 0;
	uint64 iConsumed = 0;
	bool bOk = false;

	if ( !iConsumers || (iConsumers > UINT32_MAX - iProducers) ||
		 !xbenchCountProductU32(iProducers, iCount, &iTotal) ) return 1;

	iThreads = iProducers + iConsumers;
	pJobs = (xbenchjob*)calloc(iThreads, sizeof(*pJobs));
	if ( !pJobs ) return 1;
	switch ( Kind ) {
		#if defined(XRT_FEATURE_QUEUE_SPSC)
		case BENCH_SPSC: pQueue = xrtSPSCQueueCreate(iCapacity); break;
		#endif
		case BENCH_MPSC: pQueue = xrtMPSCQueueCreate(iCapacity); break;
		case BENCH_MPMC: pQueue = xrtMPMCQueueCreate(iCapacity); break;
		default: pQueue = NULL; break;
	}
	if ( !pQueue ) {
		free(pJobs);
		return 1;
	}

	for ( ; iCreated < iThreads; iCreated++ ) {
		xbenchjob* pJob = &pJobs[iCreated];

		pJob->Start = &Start;
		pJob->Queue = pQueue;
		pJob->Run = iCreated < iConsumers ? pPlan->Consumer : pPlan->Producer;
		pJob->Data = pPlan->Data;
		pJob->Count = iCount;
		if ( iCreated >= iConsumers ) pJob->Base = (iCreated - iConsumers) * iCount;
		if ( iBatchSize ) {
			pJob->BatchSize = iBatchSize;
			pJob->Items = (ptr*)calloc(iBatchSize, sizeof(ptr));
			if ( !pJob->Items ) break;
		}
		pJob->Thread = xrtThreadCreate(__benchWorker, pJob, 0);
		if ( !pJob->Thread ) {
			free(pJob->Items);
			break;
		}
	}

	if ( iCreated != iThreads ) {
		xrtAtomic32Store(&Start.State, BENCH_FAILED, XMEMORY_RELEASE);
		(void)__benchJoin(pJobs, iCreated);
	} else {
		while ( xrtAtomic32Load(&Start.Ready, XMEMORY_ACQUIRE) != iThreads ) {
			xrtThreadYield();
		}
		xbenchTimerStart(&Timer);
		xrtAtomic32Store(&Start.State, BENCH_RUNNING, XMEMORY_RELEASE);

		bOk = __benchJoin(pJobs + iConsumers, iProducers);
		/* SPSC 由唯一生产者关闭，其他队列等全部生产者退出后再关闭。 */
		if ( Kind == BENCH_MPSC ) xrtMPSCQueueClose(pQueue);
		if ( Kind == BENCH_MPMC ) xrtMPMCQueueClose(pQueue);
		if ( !__benchJoin(pJobs, iConsumers) ) bOk = false;
		xbenchTimerStop(&Timer);

		for ( uint32 i = 0; i < iConsumers; i++ ) {
			iConsumed += pJobs[i].Consumed;
			if ( pPlan->ConsumerCounts ) pPlan->ConsumerCounts[i] = pJobs[i].Consumed;
		}
		if ( (iConsumed != iTotal) || (Timer.End <= Timer.Start) ) bOk = false;
		if ( bOk ) *pElapsedNs = Timer.End - Timer.Start;
	}

	for ( uint32 i = 0; i < iCreated; i++ ) {
		xrtThreadDestroy(pJobs[i].Thread);
		free(pJobs[i].Items);
	}
	free(pJobs);
	switch ( Kind ) {
		#if defined(XRT_FEATURE_QUEUE_SPSC)
		case BENCH_SPSC: xrtSPSCQueueDestroy(pQueue); break;
		#endif
		case BENCH_MPSC: xrtMPSCQueueDestroy(pQueue); break;
		case BENCH_MPMC: xrtMPMCQueueDestroy(pQueue); break;
		default: break;
	}
	return bOk ? 0 : 1;
}



#endif
