#include <xrt/detail/wait.h>
#include "../internal/xrt_task.h"



#if defined(XRT_FEATURE_TASK_GROUP_POOL)

/* 同步启动器参数只在 xrtTaskGroupStart 调用期间借用。 */
typedef struct xrt_task_group_pool_start {
	xtaskpool* Pool;
	xtaskproc Proc;
	ptr Data;
	const xtaskargs* Args;
	double Deadline;
	xcancel* Cancel;
	xcancel* GroupCancel;
} xrt_task_group_pool_start;



/* 在预留槽位保护下调用立即或可等待的任务池提交路径。 */
static xfuture* __xrtTaskGroupPoolStart(ptr pData)
{
	xrt_task_group_pool_start* pStart =
		(xrt_task_group_pool_start*)pData;

	if ( !pStart->GroupCancel ) {
		return xrtTaskSubmit(
			pStart->Pool,
			pStart->Proc,
			pStart->Data,
			pStart->Args
		);
	}
	return __xrtTaskPoolSubmitWait(
		pStart->Pool,
		pStart->Proc,
		pStart->Data,
		pStart->Args,
		pStart->Deadline,
		pStart->Cancel,
		pStart->GroupCancel
	);
}



/* 组令牌只在容量等待期间借给任务池。 */
static xfuture* __xrtTaskGroupPoolSubmit(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	bool bWait,
	double iDeadline,
	xcancel* pCancel
)
{
	xrt_task_group_pool_start tStart = { pPool, pProc, pData, pArgs, iDeadline, pCancel, NULL };

	if ( !pGroup || !pPool || !pProc ) {
		__xrtErrorSetInvalidArgument();
		return NULL;
	}
	if ( bWait ) {
		tStart.GroupCancel = xrtTaskGroupCancelToken(pGroup);
		if ( !tStart.GroupCancel ) return NULL;
	}
	xfuture* pFuture = xrtTaskGroupStart(pGroup, __xrtTaskGroupPoolStart, &tStart);
	if ( tStart.GroupCancel ) {
		xerror* pError = pFuture ? NULL : xrtTakeError();
		xrtCancelDestroy(tStart.GroupCancel);
		if ( pError ) __xrtErrorRestoreOwned(pError);
	}
	return pFuture;
}



/* 立即提交并原子纳入任务组。 */
XRT_API xfuture* xrtTaskGroupSubmit(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs
)
{
	return __xrtTaskGroupPoolSubmit(
		pGroup,
		pPool,
		pProc,
		pData,
		pArgs,
		false,
		INFINITY,
		NULL
	);
}



/* 永久等待任务池槽位并原子纳入任务组。 */
XRT_API xfuture* xrtTaskGroupSubmitWait(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs
)
{
	return __xrtTaskGroupSubmitUntilCancel(
		pGroup,
		pPool,
		pProc,
		pData,
		pArgs,
		INFINITY,
		NULL
	);
}



/* 在相对毫秒数内等待任务池槽位并原子纳入任务组。 */
XRT_API xfuture* xrtTaskGroupSubmitFor(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	int64 iTimeout
)
{
	return __xrtTaskGroupSubmitUntilCancel(
		pGroup,
		pPool,
		pProc,
		pData,
		pArgs,
		__xrtWaitAfter(iTimeout),
		NULL
	);
}



/* 等待任务池槽位到指定单调时钟截止时间并原子纳入组。 */
XRT_API xfuture* __xrtTaskGroupSubmitUntil(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	double iDeadline
)
{
    if ( !__xrtWaitValid(iDeadline) ) { return NULL; }

	return __xrtTaskGroupSubmitUntilCancel(
		pGroup,
		pPool,
		pProc,
		pData,
		pArgs,
		iDeadline,
		NULL
	);
}



/* 同时受截止时间、调用方取消和组取消约束地等待提交。 */
XRT_API xfuture* __xrtTaskGroupSubmitUntilCancel(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	double iDeadline,
	xcancel* pCancel
)
{
    if ( !__xrtWaitValid(iDeadline) ) { return NULL; }

	return __xrtTaskGroupPoolSubmit(
		pGroup,
		pPool,
		pProc,
		pData,
		pArgs,
		true,
		iDeadline,
		pCancel
	);
}

#endif

#if (defined(XRT_FEATURE_TASK_GROUP_POOL))
XRT_API xfuture* xrtTaskGroupSubmitForCancel(
	xtaskgroup* pGroup,
	xtaskpool* pPool,
	xtaskproc pProc,
	ptr pData,
	const xtaskargs* pArgs,
	int64 iTimeout,
	xcancel* pCancel
)
{
    return __xrtTaskGroupSubmitUntilCancel(pGroup, pPool, pProc, pData, pArgs, __xrtWaitAfter(iTimeout), pCancel);
}
#endif
