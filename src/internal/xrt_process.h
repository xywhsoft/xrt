#ifndef XRT_INTERNAL_PROCESS_H
#define XRT_INTERNAL_PROCESS_H

#include "xrt_internal.h"

#include <xrt/charset.h>
#include <xrt/process.h>
#include <xrt/sync.h>
#include <xrt/thread.h>
#if defined(XRT_FEATURE_PROCESS_RUN)
	#include <xrt/cancel.h>
#endif

#if !defined(_WIN32) && !defined(_WIN64)
	#include <sys/types.h>
#endif



#if defined(XRT_FEATURE_PROCESS)

/* Process 对象只保存平台句柄和稳定生命周期状态，不内嵌输出捕获缓冲。 */
struct xprocess {
	volatile int32 RefCount;
	volatile int32 UserRefs;
	const void* OwnershipClaim;
	bool OwnershipPublishing;
	bool OwnershipCleared;
	xmutex Lock;
	xcond Changed;
	xthread* Waiter;
	xprocessstate State;
	xprocessstatus Status;
	xprocessstop RequestedStop;
	xerror* Error;
	bool NewGroup;
	bool Terminal;
	bool CaptureIo; /* Private Run/Pipeline parent endpoints; never exposed to callers. */
	#if defined(XRT_FEATURE_PROCESS_FUTURE)
		xfuture* WaitFuture;
		xpromise* WaitPromise;
		xprocessstatus* WaitStatus;
	#endif
	#if defined(_WIN32) || defined(_WIN64)
		HANDLE Process;
		HANDLE Job;
		#if defined(XRT_FEATURE_PROCESS_TERMINAL)
			HANDLE TerminalHandle;
		#endif
		HANDLE Stdin;
		HANDLE Stdout;
		HANDLE Stderr;
		DWORD Id;
	#else
		pid_t Id;
		int Stdin;
		int Stdout;
		int Stderr;
	#endif
};



/* 在当前执行上下文建立并设置 xrt.process 结构化错误。 */
void __xrtProcessErrorSet(
	xerrkind Kind,
	xprocesserror Code,
	cstr sOperation,
	cstr sMessage,
	int iSystemCode
);



#if defined(XRT_FEATURE_PROCESS_RUN)
/* One level-triggered cancellation source for all pumps of a collector. It
 * remains live until every transfer and the cancel registration have retired. */
#define XRT_PROCESS_IO_TOKEN_CHECK_MS 100
typedef struct xprocessruniowake {
	xcancel* Cancel;
	xcancelwatch* Watch;
	#if defined(_WIN32) || defined(_WIN64)
		HANDLE Event;
	#else
		int Fds[2];
	#endif
} xprocessruniowake;

xprocess* __xrtProcessSpawnCapture(const xprocessconfig* pConfig);
#if (defined(_WIN32) || defined(_WIN64)) && defined(XRT_FEATURE_PROCESS_TERMINAL)
	void __xrtProcessCaptureTerminalRetire(xprocess* pProcess);
#endif
bool __xrtProcessRunIoWakeInit(xprocessruniowake* pWake);
void __xrtProcessRunIoWakeSignal(xprocessruniowake* pWake);
void __xrtProcessRunIoWakeUnit(xprocessruniowake* pWake);

/* Both backends check the absolute deadline and cancel source while waiting.
 * XWAIT_OK with zero count is EOF; stdin peer closure is XWAIT_CLOSED.
 * Count can also report bytes completed concurrently with timeout/cancel. */
xwaitresult __xrtProcessRunTransfer(xprocess* pProcess, xprocessstream Stream,
	void* pRead, const void* pWrite, size_t iSize, size_t* pCount,
	xprocessruniowake* pWake, double Deadline);

static inline xwaitresult __xrtProcessRunIoBudget(xprocessruniowake* pWake,
	double Deadline, int64* pRemaining)
{
	if ( xrtCancelRequested(pWake->Cancel) ) return XWAIT_CANCELLED;
	*pRemaining = __xrtWaitRemaining(Deadline);
	if ( *pRemaining < XRT_WAIT_FOREVER ) return XWAIT_ERROR;
	return *pRemaining == 0 ? XWAIT_TIMEOUT : XWAIT_OK;
}

/* Validate before consulting cancellation or acquiring any resources. */
static inline bool __xrtProcessRunValidateWait(int64 iTimeout, int64 iGrace, cstr sOp)
{
	if ( iTimeout < XRT_WAIT_FOREVER ) {
		__xrtWaitInvalid();
		return false;
	}
	if ( iGrace < 0 ) {
		__xrtProcessErrorSet(XERR_ARGUMENT, XPROCESS_ERROR_CONFIG, sOp,
			"process stop grace must be nonnegative", 0);
		return false;
	}
	return true;
}

/* Use one monotonic sample for both the deadline and the reported duration. */
static inline bool __xrtProcessRunDeadline(int64 iTimeout, double* pStart, double* pLimit)
{
	*pStart = xrtTimer();
	if ( !isfinite(*pStart) ) {
		return false; /* Preserve xrtTimer's error. */
	}
	if ( iTimeout == XRT_WAIT_FOREVER ) {
		*pLimit = INFINITY;
	} else if ( iTimeout == 0 ) {
		*pLimit = *pStart;
	} else {
		double iSeconds = (double)(iTimeout / 1000) + (double)(iTimeout % 1000) * 0.001;
		*pLimit = nextafter(*pStart + iSeconds, INFINITY);
	}
	return true;
}
#endif



#if (defined(_WIN32) || defined(_WIN64)) && \
	(defined(XRT_FEATURE_PROCESS_RUN) || defined(XRT_FEATURE_PROCESS_PIPE))
/* Parent end is overlapped; child/ConPTY end is synchronous. No inheritance
 * until the spawn path explicitly opts the child end in. */
bool __xrtProcessWinPipePair(bool bParentReads, HANDLE* pRead, HANDLE* pWrite);
#endif

/* 平台启动只在全部子进程资源就绪后把句柄提交给对象。 */
bool __xrtProcessPlatformSpawn(
	xprocess* pProcess,
	const xprocessconfig* pConfig
);



/* 平台等待填充临时状态，调用方负责原子发布。 */
bool __xrtProcessPlatformWait(
	xprocess* pProcess,
	xprocessstatus* pStatus
);



/* 平台读写函数只消费 Process 自己拥有的父端管道。 */
int64 __xrtProcessPlatformRead(
	xprocess* pProcess,
	xprocessstream Stream,
	void* pData,
	size_t iSize
);

int64 __xrtProcessPlatformWrite(
	xprocess* pProcess,
	const void* pData,
	size_t iSize
);



/* 幂等关闭一个父端管道。 */
bool __xrtProcessPlatformClose(
	xprocess* pProcess,
	xprocessstream Stream
);



/* 释放 Process 持有的全部平台对象。 */
void __xrtProcessPlatformUnit(xprocess* pProcess);



/* 返回平台进程和标准流的借用标识。 */
uint64 __xrtProcessPlatformId(const xprocess* pProcess);
intptr_t __xrtProcessPlatformNative(const xprocess* pProcess);
intptr_t __xrtProcessPlatformStream(
	const xprocess* pProcess,
	xprocessstream Stream
);



/* 平台停止操作不等待退出。 */
bool __xrtProcessPlatformInterrupt(xprocess* pProcess);
bool __xrtProcessPlatformTerminate(xprocess* pProcess);
bool __xrtProcessPlatformKill(xprocess* pProcess);
bool __xrtProcessPlatformKillTree(xprocess* pProcess);



#if defined(XRT_FEATURE_PROCESS_FUTURE)
/* 在终态发布后完成已安装的共享等待 Future。 */
void __xrtProcessFutureComplete(xprocess* pProcess);
#endif



#if defined(XRT_FEATURE_PROCESS_TERMINAL)
/* 平台终端能力、启动与尺寸调整由对应 Process 后端实现。 */
bool __xrtProcessTerminalSupportedPlatform(void);
bool __xrtProcessTerminalResizePlatform(
	xprocess* pProcess,
	uint32 iColumns,
	uint32 iRows
);
#endif

#endif

#endif
