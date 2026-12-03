#include <xrt/detail/wait.h>
#include "../internal/xrt_process_run.h"



#if defined(XRT_FEATURE_PROCESS_RUN)

/* 每个输出泵独占自己的动态缓冲，不需要共享数据锁。 */
typedef struct xprocessrunpump {
	struct xprocessrunstate* State;
	xprocessstream Stream;
	xbuffer Buffer;
	xthread* Thread;
	size_t Limit;
	bool Truncated;
} xprocessrunpump;



/* 输入泵只借用 Run 调用期间稳定的输入视图。 */
typedef struct xprocessruninput {
	struct xprocessrunstate* State;
	xbytesview Input;
	xthread* Thread;
	size_t Written;
} xprocessruninput;



/* Run 状态只同步失败发布；三个泵的具体数据保持单写者。 */
typedef struct xprocessrunstate {
	xmutex Lock;
	xprocess* Process;
	xcancel* Control;
	xprocessruniowake Io;
	double Deadline;
	xwaitresult IoStop;
	xprocessrunoptions Options;
	xerror* Error;
	bool Failed;
	bool Terminal;
	xprocessrunpump Stdout;
	xprocessrunpump Stderr;
	xprocessruninput Stdin;
} xprocessrunstate;



/* 取消监听只唤醒 Process 条件变量，不在请求线程执行信号操作。 */
static void __xrtProcessWaitCancel(ptr pData)
{
	xprocess* pProcess = (xprocess*)pData;

	(void)xrtMutexLock(&pProcess->Lock);
	(void)xrtCondBroadcast(&pProcess->Changed);
	(void)xrtMutexUnlock(&pProcess->Lock);
}



/* 等待终态、Deadline 或取消，完成终态优先于同时发生的取消。 */
XRT_API xwaitresult __xrtProcessWaitUntilCancel(
	xprocess* pProcess,
	double iDeadline,
	xcancel* pCancel
)
{
    if ( !__xrtWaitValid(iDeadline) ) { return XWAIT_ERROR; }

	xcancelwatch* pWatch;
	xwaitresult Result = XWAIT_OK;
	xerror* pError = NULL;

	if ( pCancel == NULL ) {
		return __xrtProcessWaitUntil(pProcess, iDeadline);
	}
	if ( pProcess == NULL ) {
		__xrtProcessErrorSet(
			XERR_ARGUMENT,
			XPROCESS_ERROR_ARGUMENT,
			"wait.cancel",
			"process is null",
			0
		);
		return XWAIT_ERROR;
	}
	pWatch = xrtCancelWatch(pCancel, __xrtProcessWaitCancel, pProcess);
	if ( pWatch == NULL ) {
		return XWAIT_ERROR;
	}
	(void)xrtMutexLock(&pProcess->Lock);
	while ( pProcess->State != XPROCESS_EXITED ) {
		if ( xrtCancelRequested(pCancel) ) {
			Result = XWAIT_CANCELLED;
			break;
		}
		Result = __xrtCondWaitUntil(
			&pProcess->Changed,
			&pProcess->Lock,
			iDeadline
		);
		if ( Result == XWAIT_TIMEOUT && pProcess->State == XPROCESS_EXITED ) {
			Result = XWAIT_OK;
		}
		if ( Result != XWAIT_OK ) {
			break;
		}
	}
	if ( (Result == XWAIT_OK) &&
		(pProcess->Status.Kind == XPROCESS_EXIT_LOST) ) {
		pError = xrtErrorRef(pProcess->Error);
		Result = XWAIT_ERROR;
	}
	(void)xrtMutexUnlock(&pProcess->Lock);
	xrtCancelUnwatch(pWatch);
	if ( pError != NULL ) {
		xrtSetError(pError);
		xrtErrorFree(pError);
	}
	return Result;
}



/* The callback only wakes native I/O. It never runs a pump or user callback. */
static void __xrtProcessRunIoNotify(ptr pData)
{
	__xrtProcessRunIoWakeSignal((xprocessruniowake*)pData);
}

bool __xrtProcessRunIoInit(xprocessruniowake* pWake, xcancel* pCancel)
{
	if ( !__xrtProcessRunIoWakeInit(pWake) ) return false;
	pWake->Cancel = pCancel;
	pWake->Watch = xrtCancelWatch(pCancel, __xrtProcessRunIoNotify, pWake);
	if ( pWake->Watch ) return true;
	__xrtProcessRunIoWakeUnit(pWake);
	return false;
}

void __xrtProcessRunIoUnit(xprocessruniowake* pWake)
{
	if ( !pWake->Watch ) return;
	/* Storage is borrowed by the callback. A failed unwatch cannot authorize
	 * release of the wake source or return of the containing stack frame. */
	if ( !xrtCancelUnwatchChecked(pWake->Watch) ) abort();
	pWake->Watch = NULL;
	__xrtProcessRunIoWakeUnit(pWake);
}

void __xrtProcessRunIoStopped(xmutex* pLock, xwaitresult* pFirst,
	xcancel* pCancel, xwaitresult Result)
{
	if ( Result != XWAIT_TIMEOUT && Result != XWAIT_CANCELLED ) return;
	(void)xrtMutexLock(pLock);
	if ( *pFirst == XWAIT_OK ) *pFirst = Result;
	(void)xrtMutexUnlock(pLock);
	(void)xrtCancelRequest(pCancel);
}

bool __xrtProcessRunWaitThread(xthread* pThread)
{
	bool bOk = xrtThreadWait(pThread) == XWAIT_OK;
	/* A wait error does not prove the owner released the borrowed state. */
	if ( !bOk ) {
		while ( xrtThreadState(pThread) != XTHREAD_FINISHED ) xrtThreadYield();
	}
	return bOk;
}

bool __xrtProcessRunJoinPump(xthread** ppThread)
{
	xthread* pThread = *ppThread;
	if ( !pThread ) return true;
	bool bOk = __xrtProcessRunWaitThread(pThread);
	xrtThreadDestroy(pThread);
	*ppThread = NULL;
	return bOk;
}

/* 初始化空 Result，并把退出码设为尚不可用。 */
static void __xrtProcessResultInit(xprocessresult* pResult)
{
	memset(pResult, 0, sizeof(xprocessresult));
	pResult->Status.Kind = XPROCESS_EXIT_NONE;
	pResult->Status.Code = -1;
	pResult->Wait = XWAIT_ERROR;
}



/* 只发布 Run 的第一个基础设施错误，并请求内部取消。 */
static void __xrtProcessRunFail(
	xprocessrunstate* pState,
	xerror* pError
)
{
	bool bRequest = false;

	if ( pError == NULL ) {
		__xrtProcessErrorSet(
			XERR_INTERNAL,
			XPROCESS_ERROR_WAIT,
			"run",
			"process run failed without an error",
			0
		);
		pError = xrtTakeError();
	}
	(void)xrtMutexLock(&pState->Lock);
	if ( !pState->Failed ) {
		pState->Failed = true;
		pState->Error = pError;
		pError = NULL;
		bRequest = true;
	}
	(void)xrtMutexUnlock(&pState->Lock);
	xrtErrorFree(pError);
	if ( bRequest ) {
		(void)xrtCancelRequest(pState->Control);
	}
}



/* 返回 Run 是否已由任意工作线程发布失败。 */
static bool __xrtProcessRunFailed(xprocessrunstate* pState)
{
	bool bFailed;

	(void)xrtMutexLock(&pState->Lock);
	bFailed = pState->Failed;
	(void)xrtMutexUnlock(&pState->Lock);
	return bFailed;
}



/* 按策略把一块输出追加到有界动态窗口。 */
bool __xrtProcessCaptureAppend(
	xbuffer* pBuffer,
	size_t iLimit,
	xprocessoverflow Overflow,
	bool* pTruncated,
	xbytesview Data
)
{
	size_t iAvailable;
	size_t iKeep;
	size_t iRemove;

	iAvailable = (pBuffer->Size < iLimit) ?
		(iLimit - pBuffer->Size) : 0u;
	if ( Data.Size <= iAvailable ) {
		return xrtBufferAppend(pBuffer, Data);
	}
	*pTruncated = true;
	if ( Overflow == XPROCESS_OVERFLOW_ERROR ) {
		__xrtProcessErrorSet(
			XERR_RANGE,
			XPROCESS_ERROR_LIMIT,
			"run.capture",
			"process output exceeded its capture limit",
			0
		);
		return false;
	}
	if ( Overflow == XPROCESS_OVERFLOW_KEEP_FIRST ) {
		iKeep = iAvailable;
		return (iKeep == 0u) || xrtBufferAppend(
			pBuffer,
			(xbytesview){ Data.Data, iKeep }
		);
	}
	if ( iLimit == 0u ) {
		return true;
	}
	if ( Data.Size >= iLimit ) {
		return xrtBufferAssign(
			pBuffer,
			(xbytesview){
				Data.Data + (Data.Size - iLimit),
				iLimit
			}
		);
	}
	iRemove = (pBuffer->Size + Data.Size) - iLimit;
	if ( (iRemove != 0u) &&
		!xrtBufferRemove(pBuffer, 0u, iRemove) ) {
		return false;
	}
	return xrtBufferAppend(pBuffer, Data);
}



/* 持续排空一个输出流，并独立执行回调与有界捕获。 */
static int32 __xrtProcessRunOutput(ptr pData)
{
	xprocessrunpump* pPump = (xprocessrunpump*)pData;
	unsigned char pDataBuffer[16384];

	while ( true ) {
		size_t iRead;
		xprocessrunstate* pState = pPump->State;
		xwaitresult Status = __xrtProcessRunTransfer(pState->Process, pPump->Stream,
			pDataBuffer, NULL, sizeof(pDataBuffer), &iRead, &pState->Io, pState->Deadline);
		if ( Status == XWAIT_ERROR ) {
			__xrtProcessRunFail(pState, xrtTakeError());
			break;
		}
		if ( Status == XWAIT_CLOSED || (Status == XWAIT_OK && !iRead) ) break;
		if ( Status != XWAIT_OK ) {
			pPump->Truncated = true;
			__xrtProcessRunIoStopped(&pState->Lock, &pState->IoStop, pState->Control, Status);
			if ( !iRead ) break;
		}
		xbytesview Data = {pDataBuffer, iRead};
		/* Preserve data completed by the OS while cancellation retired the
		 * transfer, without initiating another callback for that late chunk. */
		if ( Status == XWAIT_OK && (pPump->State->Options.Output != NULL) &&
			!pPump->State->Options.Output(
				pPump->Stream,
				Data,
				pPump->State->Options.UserData
			) ) {
			__xrtProcessErrorSet(
				XERR_IO,
				XPROCESS_ERROR_CALLBACK,
				"run.output",
				"process output callback rejected a chunk",
				0
			);
			__xrtProcessRunFail(pPump->State, xrtTakeError());
			break;
		}
		if ( !__xrtProcessCaptureAppend(
			&pPump->Buffer,
			pPump->Limit,
			pPump->State->Options.Overflow,
			&pPump->Truncated,
			Data
		) ) {
			__xrtProcessRunFail(pPump->State, xrtTakeError());
			break;
		}
		if ( Status != XWAIT_OK ) break;
	}
	if ( !xrtProcessClose(pPump->State->Process, pPump->Stream) ) {
		__xrtProcessRunFail(pPump->State, xrtTakeError());
	}
	return __xrtProcessRunFailed(pPump->State) ? -1 : 0;
}



/* 为一次性终端输入追加平台控制台可识别的 EOF 序列。 */
static void __xrtProcessRunTerminalEof(xprocessruninput* pInput)
{
	#if defined(_WIN32) || defined(_WIN64)
		static const unsigned char arrLineEof[] = {
			'\r', '\n', 0x1Au, '\r', '\n'
		};
		static const unsigned char arrEof[] = { 0x1Au, '\r', '\n' };
		const unsigned char* pEof = arrEof;
		size_t iEofSize = sizeof(arrEof);
	#else
		static const unsigned char arrEof[] = { 0x04u, 0x04u };
		const unsigned char* pEof = arrEof;
		size_t iEofSize = sizeof(arrEof);
	#endif
	size_t iOffset = 0u;

	#if defined(_WIN32) || defined(_WIN64)
		/* Ctrl-Z 只有在新行起点才表示控制台 EOF。 */
		if ( (pInput->Input.Size != 0u) &&
			(pInput->Input.Data[pInput->Input.Size - 1u] != '\r') &&
			(pInput->Input.Data[pInput->Input.Size - 1u] != '\n') ) {
			pEof = arrLineEof;
			iEofSize = sizeof(arrLineEof);
		}
	#endif
	while ( iOffset < iEofSize ) {
		size_t iWrite;
		xprocessrunstate* pState = pInput->State;
		xwaitresult Status = __xrtProcessRunTransfer(pState->Process, XPROCESS_STDIN,
			NULL, pEof + iOffset, iEofSize - iOffset, &iWrite, &pState->Io, pState->Deadline);
		if ( Status == XWAIT_ERROR ) __xrtProcessRunFail(pState, xrtTakeError());
		else __xrtProcessRunIoStopped(&pState->Lock, &pState->IoStop, pState->Control, Status);
		if ( Status != XWAIT_OK ) break;
		iOffset += iWrite;
	}
}



/* 写完借用输入后发送 EOF，短写和提前关闭由结果字节数表达。 */
static int32 __xrtProcessRunInput(ptr pData)
{
	xprocessruninput* pInput = (xprocessruninput*)pData;

	xprocessrunstate* pState = pInput->State;
	while ( pInput->Written < pInput->Input.Size ) {
		size_t iWrite;
		xwaitresult Status = __xrtProcessRunTransfer(pState->Process, XPROCESS_STDIN,
			NULL, pInput->Input.Data + pInput->Written, pInput->Input.Size - pInput->Written,
			&iWrite, &pState->Io, pState->Deadline);
		pInput->Written += iWrite;
		if ( Status == XWAIT_ERROR ) __xrtProcessRunFail(pState, xrtTakeError());
		else __xrtProcessRunIoStopped(&pState->Lock, &pState->IoStop, pState->Control, Status);
		if ( Status != XWAIT_OK ) break;
	}
	if ( pState->Terminal && !xrtCancelRequested(pState->Control) ) {
		__xrtProcessRunTerminalEof(pInput);
	}
	/* On Windows leave a normal ConPTY input open for its waiter; on
	 * cancellation there is no further console input to preserve. */
	bool bClose = true;
	#if defined(_WIN32) || defined(_WIN64)
		bClose = !pState->Terminal || xrtCancelRequested(pState->Control);
	#endif
	if ( bClose && !xrtProcessClose(pState->Process, XPROCESS_STDIN) ) {
		__xrtProcessRunFail(pState, xrtTakeError());
	}
	return 0;
}



/* 丢弃一次预期失败的停止错误。 */
static void __xrtProcessRunDiscardError(void)
{
	xerror* pError = xrtTakeError();

	xrtErrorFree(pError);
}



/* 在控制流超时、取消或内部失败后执行固定分级收口。 */
bool __xrtProcessRunStop(
	xprocess* pProcess,
	int64 iGrace
)
{
	if ( xrtProcessState(pProcess) == XPROCESS_EXITED ) {
		return true;
	}
	if ( !xrtProcessInterrupt(pProcess) ) {
		__xrtProcessRunDiscardError();
	}
	if ( xrtProcessWaitFor(pProcess, iGrace) == XWAIT_OK ) {
		return true;
	}
	if ( !xrtProcessTerminate(pProcess) ) {
		__xrtProcessRunDiscardError();
	}
	if ( xrtProcessWaitFor(pProcess, iGrace) == XWAIT_OK ) {
		return true;
	}
	if ( !xrtProcessKillTree(pProcess) ) {
		__xrtProcessRunDiscardError();
		if ( !xrtProcessKill(pProcess) ) {
			return false;
		}
	}
	return xrtProcessWait(pProcess) == XWAIT_OK;
}



/* 依次等待并释放 Run 创建的全部工作线程。 */
static bool __xrtProcessRunThreadsJoin(xprocessrunstate* pState)
{
	bool bOk = true;
	if ( !__xrtProcessRunJoinPump(&pState->Stdin.Thread) ) bOk = false;
	if ( !__xrtProcessRunJoinPump(&pState->Stdout.Thread) ) bOk = false;
	if ( !__xrtProcessRunJoinPump(&pState->Stderr.Thread) ) bOk = false;
	return bOk;
}



/* 初始化默认 Run 选项。 */
XRT_API bool xrtProcessRunOptionsInit(xprocessrunoptions* pOptions)
{
	if ( pOptions == NULL ) {
		__xrtProcessErrorSet(
			XERR_ARGUMENT,
			XPROCESS_ERROR_ARGUMENT,
			"run.config",
			"process run options output is null",
			0
		);
		return false;
	}
	memset(pOptions, 0, sizeof(xprocessrunoptions));
	pOptions->Timeout = XRT_WAIT_FOREVER;
	pOptions->StopGrace = INT64_C(250);
	pOptions->StdoutLimit = XPROCESS_CAPTURE_LIMIT_DEFAULT;
	pOptions->StderrLimit = XPROCESS_CAPTURE_LIMIT_DEFAULT;
	pOptions->Overflow = XPROCESS_OVERFLOW_ERROR;
	return true;
}



/* 释放 Result 持有的两个输出。 */
XRT_API void xrtProcessResultUnit(xprocessresult* pResult)
{
	if ( pResult == NULL ) {
		return;
	}
	xrtFree(pResult->Stdout);
	xrtFree(pResult->Stderr);
	__xrtProcessResultInit(pResult);
}



/* 成功结果必须是正常零退出且未经过超时或取消控制流。 */
XRT_API bool xrtProcessResultSuccess(const xprocessresult* pResult)
{
	return (pResult != NULL) && (pResult->Wait == XWAIT_OK) &&
		(pResult->Status.Kind == XPROCESS_EXIT_CODE) &&
		(pResult->Status.Code == 0);
}



/* 运行进程并收口有界输出。 */
XRT_API bool xrtProcessRun(
	const xprocessconfig* pConfig,
	const xprocessrunoptions* pOptions,
	xprocessresult* pResult
)
{
	xprocessrunoptions Options;
	xprocessrunstate State;
	xprocessconfig Config;
	xprocess* pProcess = NULL;
	xwaitresult Wait;
	double iStart, Limit;
	bool bNeedInput;
	bool bOk = false;
	bool bLockReady = false;


	if ( pResult != NULL ) {
		__xrtProcessResultInit(pResult);
	}
	if ( (pConfig == NULL) || (pResult == NULL) ) {
		__xrtProcessErrorSet(
			XERR_ARGUMENT,
			XPROCESS_ERROR_ARGUMENT,
			"run",
			"process run argument is null",
			0
		);
		return false;
	}
	if ( pOptions == NULL ) {
		(void)xrtProcessRunOptionsInit(&Options);
	} else {
		Options = *pOptions;
	}
	if ( ((Options.Input.Data == NULL) && (Options.Input.Size != 0u)) ||
		(Options.Overflow < XPROCESS_OVERFLOW_ERROR) ||
		(Options.Overflow > XPROCESS_OVERFLOW_KEEP_LAST) ) {
		__xrtProcessErrorSet(
			XERR_VALUE,
			XPROCESS_ERROR_CONFIG,
			"run.config",
			"process run options are invalid",
			0
		);
		return false;
	}
	if ( !__xrtProcessRunValidateWait(Options.Timeout, Options.StopGrace, "run.config") ) {
		return false;
	}
	if ( (Options.Cancel != NULL) && xrtCancelRequested(Options.Cancel) ) {
		pResult->Wait = XWAIT_CANCELLED;
		return true;
	}
	if ( !__xrtProcessRunDeadline(Options.Timeout, &iStart, &Limit) ) {
		return false;
	}
	memset(&State, 0, sizeof(State));
	State.Options = Options;
	State.Deadline = Limit;
	State.Stdout.State = &State;
	State.Stdout.Stream = XPROCESS_STDOUT;
	State.Stdout.Limit = Options.StdoutLimit;
	State.Stderr.State = &State;
	State.Stderr.Stream = XPROCESS_STDERR;
	State.Stderr.Limit = Options.StderrLimit;
	State.Stdin.State = &State;
	State.Stdin.Input = Options.Input;
	if ( !xrtMutexInit(&State.Lock) ) {
		goto cleanup;
	}
	bLockReady = true;
	(void)xrtBufferInit(&State.Stdout.Buffer);
	(void)xrtBufferInit(&State.Stderr.Buffer);
	State.Control = xrtCancelChild(Options.Cancel);
	if ( State.Control == NULL || !__xrtProcessRunIoInit(&State.Io, State.Control) ) {
		goto cleanup;
	}
	Config = *pConfig;
	Config.Stdout.Mode = XPROCESS_IO_PIPE;
	if ( Config.Terminal ) {
		Config.Stderr.Mode = XPROCESS_IO_MERGE;
	} else if ( Config.Stderr.Mode != XPROCESS_IO_MERGE ) {
		Config.Stderr.Mode = XPROCESS_IO_PIPE;
	}
	bNeedInput = Config.Terminal ||
		(Options.Input.Data != NULL) ||
		(Options.Input.Size != 0u) ||
		(Config.Stdin.Mode == XPROCESS_IO_PIPE);
	if ( bNeedInput ) {
		Config.Stdin.Mode = XPROCESS_IO_PIPE;
	}
	pProcess = __xrtProcessSpawnCapture(&Config);
	if ( pProcess == NULL ) {
		goto cleanup;
	}
	State.Process = pProcess;
	State.Terminal = Config.Terminal;
	State.Stdout.Thread = xrtThreadCreate(
		__xrtProcessRunOutput,
		&State.Stdout,
		0u
	);
	if ( State.Stdout.Thread == NULL ) {
		goto stop_failed;
	}
	if ( Config.Stderr.Mode != XPROCESS_IO_MERGE ) {
		State.Stderr.Thread = xrtThreadCreate(
			__xrtProcessRunOutput,
			&State.Stderr,
			0u
		);
		if ( State.Stderr.Thread == NULL ) {
			goto stop_failed;
		}
	}
	if ( bNeedInput ) {
		State.Stdin.Thread = xrtThreadCreate(
			__xrtProcessRunInput,
			&State.Stdin,
			0u
		);
		if ( State.Stdin.Thread == NULL ) {
			goto stop_failed;
		}
	}
	Wait = __xrtProcessWaitUntilCancel(
		pProcess,
		Limit,
		State.Control
	);
	if ( Wait == XWAIT_ERROR ) {
		__xrtProcessRunFail(&State, xrtTakeError());
	}
	if ( Wait != XWAIT_OK ) {
		__xrtProcessRunIoStopped(&State.Lock, &State.IoStop, State.Control, Wait);
		if ( !__xrtProcessRunStop(pProcess, Options.StopGrace) ) {
			__xrtProcessRunFail(&State, xrtTakeError());
		}
	}
	if ( !__xrtProcessRunThreadsJoin(&State) ) {
		__xrtProcessRunFail(&State, xrtTakeError());
	}
	if ( !xrtProcessStatus(pProcess, &pResult->Status) ) {
		__xrtProcessRunFail(&State, xrtTakeError());
	}
	pResult->Wait = __xrtProcessRunFailed(&State) ? XWAIT_ERROR : State.IoStop;
	pResult->InputWritten = State.Stdin.Written;
	pResult->Stdout = xrtBufferTake(
		&State.Stdout.Buffer,
		&pResult->StdoutSize,
		NULL
	);
	pResult->Stderr = xrtBufferTake(
		&State.Stderr.Buffer,
		&pResult->StderrSize,
		NULL
	);
	pResult->StdoutTruncated = State.Stdout.Truncated;
	pResult->StderrTruncated = State.Stderr.Truncated;
	pResult->Duration = __xrtWaitElapsedMs(iStart);
	bOk = !__xrtProcessRunFailed(&State);
	goto cleanup;

stop_failed:
	__xrtProcessRunFail(&State, xrtTakeError());
	/* ConPTY must not wait for a reader that was never started. */
	if ( State.Stdout.Thread == NULL ) (void)xrtProcessClose(pProcess, XPROCESS_STDOUT);
	(void)__xrtProcessRunStop(pProcess, Options.StopGrace);
	(void)__xrtProcessRunThreadsJoin(&State);
	goto cleanup;

cleanup:
	{
	/* Keep the first infrastructure error alive across stop/join/destruction.
	 * In particular stop_failed owns it in State, not in the thread slot. */
	xerror* pFailure = NULL;
	if ( !bOk ) {
		pFailure = State.Error;
		State.Error = NULL;
		if ( pFailure == NULL ) pFailure = xrtTakeError();
		else xrtClearError();
	}
	if ( pProcess != NULL ) {
		/* ProcessWait publishes the exit status before the private waiter
		 * retires its process reference and thread context. A synchronous Run
		 * must join that owner too, not leave a detached cleanup tail. */
		if ( !__xrtProcessRunWaitThread(pProcess->Waiter) ) {
			if ( pFailure == NULL ) pFailure = xrtTakeError();
			else xrtClearError();
			bOk = false;
		}
		xrtProcessDestroy(pProcess);
	}
	__xrtProcessRunIoUnit(&State.Io);
	xrtCancelDestroy(State.Control);
	xrtBufferUnit(&State.Stdout.Buffer);
	xrtBufferUnit(&State.Stderr.Buffer);
	xrtErrorFree(State.Error);
	if ( bLockReady ) {
		(void)xrtMutexUnit(&State.Lock);
	}
	if ( pFailure != NULL ) {
		xrtClearError();
		xrtSetErrorTake(pFailure);
	}
	return bOk;
	}
}



/* 直接执行常用 Helper 使用 NULL stdin 和默认有界捕获。 */
XRT_API bool xrtProcessCapture(
	cstr sProgram,
	const cstr* pArgs,
	size_t iArgCount,
	xprocessresult* pResult
)
{
	xprocessconfig Config;

	if ( !xrtProcessConfigInit(&Config) ) {
		return false;
	}
	Config.Program = sProgram;
	Config.Args = pArgs;
	Config.ArgCount = iArgCount;
	Config.Stdin.Mode = XPROCESS_IO_NULL;
	return xrtProcessRun(&Config, NULL, pResult);
}



/* Shell 常用 Helper 使用 NULL stdin 和默认有界捕获。 */
XRT_API bool xrtProcessShell(
	cstr sCommand,
	xprocessresult* pResult
)
{
	xprocessconfig Config;

	if ( !xrtProcessShellConfigInit(&Config, sCommand) ) {
		return false;
	}
	Config.Stdin.Mode = XPROCESS_IO_NULL;
	return xrtProcessRun(&Config, NULL, pResult);
}

#endif

#if (defined(XRT_FEATURE_PROCESS_RUN))
XRT_API xwaitresult xrtProcessWaitForCancel(
	xprocess* pProcess,
	int64 iTimeout,
	xcancel* pCancel
)
{
    return __xrtProcessWaitUntilCancel(pProcess, __xrtWaitAfter(iTimeout), pCancel);
}
#endif
