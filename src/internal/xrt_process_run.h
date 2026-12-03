#ifndef XRT_INTERNAL_PROCESS_RUN_H
#define XRT_INTERNAL_PROCESS_RUN_H

#include "xrt_process.h"

#include <xrt/buffer.h>
#include <xrt/cancel.h>



#if defined(XRT_FEATURE_PROCESS_RUN)

/* 按统一策略把一块输出追加到有界捕获窗口。 */
bool __xrtProcessCaptureAppend(
	xbuffer* pBuffer,
	size_t iLimit,
	xprocessoverflow Overflow,
	bool* pTruncated,
	xbytesview Data
);



/* Arm the collector's level-triggered I/O wake source. Unwatch before
 * destroying it, after all pumps have retired. */
bool __xrtProcessRunIoInit(xprocessruniowake* pWake, xcancel* pCancel);
void __xrtProcessRunIoUnit(xprocessruniowake* pWake);
void __xrtProcessRunIoStopped(xmutex* pLock, xwaitresult* pFirst,
	xcancel* pCancel, xwaitresult Result);
bool __xrtProcessRunWaitThread(xthread* pThread);
bool __xrtProcessRunJoinPump(xthread** ppThread);

/* 对单个仍在运行的进程执行 Interrupt、Terminate、KillTree 分级停止。 */
bool __xrtProcessRunStop(
	xprocess* pProcess,
	int64 iGrace
);

#endif

#endif
