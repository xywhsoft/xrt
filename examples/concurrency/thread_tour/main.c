/*
 * 范例：concurrency/thread_tour —— 线程生命周期/TLS/停止协作补集
 * ----------------------------------------------------------------
 * 演示 API：
 *   【生命周期】  xrtThreadRef / WaitFor / State /
 *                ExitCode / ThreadId
 *   【停止协作】  xrtThreadStop（请求停止）/ StopRequested（对象侧）/
 *                Stopping（线程内自检）
 *   【TLS 补集】  xrtThreadKeyTake（取出并清空）/ KeysClear（全部清空）
 *   【当前线程】  xrtThreadCurrent（工作线程内自检）
 * 模块宏：XRT_MODULE_THREAD，TLS 演示另启用 XRT_MODULE_THREAD_KEY
 * 编译（单头形态，Windows）：
 *   gcc -O1 -DXRT_MODULE_ALL -I single -include xrt.h impl.c ${BS}
 *       examples/concurrency/thread_tour/main.c -lws2_32 -liphlpapi
 * 预期输出：
 *   thread: wait-for state=1 exit=42 id!=0
 *   thread: stop-requested inside=1 outside=1
 *   thread: tls take/clear ok  （启用线程局部键时）
 *   thread: current inside=1 main=0
 *
 * 停止是协作式：主线程 Stop 请求 → 工作线程轮询
 *   StopRequested 自愿退出；Stopping 只在目标线程内为真。
 */

#include <stdio.h>
#include <xrt.h>

/* 简单工作线程返回退出码 42。 */
static int32 exampleWorker(ptr pData)
{
	(void)pData;
	return 42;
}

/* 工作线程用 Stopping 自检，主线程通过线程对象检查停止请求。 */
static int32 exampleStopWorker(ptr pData)
{
	double iDeadline = xrtTimer() + 3.0;
	(void)pData;

	while ( !xrtThreadStopping() ) {
		if ( xrtTimer() >= iDeadline ) return -1;
		xrtThreadYield();
	}
	return xrtThreadCurrent() ? 7 : -1;
}

#if defined(XRT_FEATURE_THREAD_KEY)
/* TLS 工作线程：取出不析构，再次设置后显式清空。 */
static int32 exampleTlsWorker(ptr pData)
{
	xthreadkey* pKey = (xthreadkey*)pData;
	uint64 Sentinel = 0xABCD;

	return xrtThreadKeySet(pKey, &Sentinel) &&
		xrtThreadKeyTake(pKey) == &Sentinel &&
		xrtThreadKeyGet(pKey) == NULL &&
		xrtThreadKeySet(pKey, &Sentinel) &&
		xrtThreadKeysClear() && xrtThreadKeyGet(pKey) == NULL;
}
#endif

int main(void)
{
	xthread* pThread = NULL;
	xthread* pRef = NULL;
	xthread* pStop = NULL;
	int iResult = 1;

	/* ---- 生命周期：限时等待并检查退出码 ---- */
	pThread = xrtThreadCreate(exampleWorker, NULL, 0u);
	if ( (pThread == NULL) ||
		(xrtThreadWaitFor(pThread, INT64_C(3000)) != XWAIT_OK) ||
		(xrtThreadState(pThread) != XTHREAD_FINISHED) ||
		(xrtThreadExitCode(pThread) != 42) ||
		(xrtThreadId(pThread) == 0u) ) {
		goto Cleanup;
	}
	pRef = xrtThreadRef(pThread);
	if ( pRef != pThread ) {
		goto Cleanup;
	}
	xrtThreadDestroy(pRef);  /* Ref 那份 */
	pRef = NULL;
	printf("thread: wait-for state=1 exit=42 id!=0\n");
	xrtThreadDestroy(pThread);
	pThread = NULL;

	/* ---- 停止协作 ---- */
	pStop = xrtThreadCreate(exampleStopWorker, NULL, 0u);
	if ( pStop == NULL ) {
		goto Cleanup;
	}
	/* 等待尚未发出停止请求的线程，超时后请求协作退出。 */
	if ( xrtThreadWaitFor(pStop, 1) != XWAIT_TIMEOUT ) goto Cleanup;
	if ( !xrtThreadStop(pStop) ) {
		goto Cleanup;
	}
	if ( xrtThreadWaitFor(pStop, INT64_C(3000)) != XWAIT_OK ) {
		goto Cleanup;
	}
	if ( !xrtThreadStopRequested(pStop) ||
		(xrtThreadExitCode(pStop) != 7) ) {
		goto Cleanup;
	}
	printf("thread: stop-requested inside=1 outside=1\n");
	xrtThreadDestroy(pStop);
	pStop = NULL;

	#if defined(XRT_FEATURE_THREAD_KEY)
	{
		xthreadkey* pKey = xrtThreadKeyCreate(NULL);
		if ( !pKey ) goto Cleanup;
		xthread* pTls = xrtThreadCreate(exampleTlsWorker, pKey, 0u);
		bool bOk = pTls && xrtThreadWait(pTls) == XWAIT_OK &&
			xrtThreadExitCode(pTls) == 1 && xrtThreadKeyGet(pKey) == NULL;

		xrtThreadDestroy(pTls);
		if ( !xrtThreadKeyDestroy(pKey) || !bOk ) goto Cleanup;
		printf("thread: tls take/clear ok\n");
	}
	#endif
	printf("thread: current inside=1 main=%d\n",
		xrtThreadCurrent() != NULL ? 1 : 0);
	iResult = 0;

Cleanup:
	xrtThreadDestroy(pStop);
	xrtThreadDestroy(pRef);
	xrtThreadDestroy(pThread);
	return iResult;
}
