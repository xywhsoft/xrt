/*
 * 范例：concurrency/coroutine_tour —— 协程示例（调度/生命周期/事件）
 * ----------------------------------------------------------------
 * 演示 API：
 *   【调度器】CreateLimit、Post、PostOwned、Step、PollFor、Alive
 *   【生命周期】Current、State、Term、Error、CancelToken、Stopping、Backend、SleepFor
 *   【等待】JoinFor、ParkFor、Wake
 *   【事件】Create、Destroy、Set、Reset、TryAwait、AwaitFor、Await
 * 模块宏：XRT_MODULE_COROUTINE_EVENT
 * 编译（仓库根目录，Windows 单头版）：
 *   gcc -O1 -DXRT_MODULE_COROUTINE_EVENT -DXRT_IMPLEMENTATION -I single examples/concurrency/coroutine_tour/main.c -o coroutine_tour.exe
 * 预期输出：
 *   coroutine: step-mode poll=ok/closed alive=0
 *   coroutine: lifecycle term=1 backend=fiber-win
 *   coroutine: join first=1 retry=0 park-wake=0 park-timeout=1
 *   coroutine: events try/for/await = 3 woken=3
 *   coroutine: post-owned destroyed=1
 *
 * 主线程按步骤驱动事件，协程挂起等待时由调度器运行其他协程。
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <xrt.h>

#define EXAMPLE_SHORT_MS	INT64_C(1)
#define EXAMPLE_LONG_MS	INT64_C(5000)

/* PostOwned 析构计数。 */
static int g_Destroyed = 0;

static void examplePostDestroy(ptr pData)
{
	(void)pData;
	g_Destroyed = g_Destroyed + 1;
}

static void examplePostProc(xcosched* pSched, ptr pData)
{
	(void)pSched;
	(void)pData;
}

/* ---- 生命周期协程：在协程内做自省，SleepFor 后返回。 */
typedef struct examplelife {
	const char* sBackend;
	int iRunning;
	int iStopping;
	xcancel* pToken;
	xcosched* pSched;
} examplelife;

static ptr exampleCoLife(ptr pData)
{
	examplelife* pJob = (examplelife*)pData;
	xcoro* pSelf = xrtCoCurrent();

	pJob->sBackend = xrtCoBackend();
	pJob->iRunning = xrtCoState(pSelf) == XCORO_RUNNING ? 1 : 0;
	pJob->iStopping = xrtCoStopping() ? 1 : 0;
	pJob->pToken = xrtCoCancelToken(pSelf);
	pJob->pSched = xrtCoSchedCurrent();
	(void)xrtCoSleepFor(EXAMPLE_SHORT_MS);
	return (ptr)1;
}

/* 先等待挂起的目标，超时后唤醒它，再等待它返回。 */
typedef struct examplejoin {
	xcoro* pTarget;
	int iForResult;
	int iRetryResult;
} examplejoin;

static ptr exampleCoJoiner(ptr pData)
{
	examplejoin* pJob = (examplejoin*)pData;

	pJob->iForResult = (int)xrtCoJoinFor(pJob->pTarget,
		EXAMPLE_SHORT_MS);
	if ( !xrtCoWake(pJob->pTarget) ) {
		pJob->iRetryResult = XWAIT_ERROR;
		return NULL;
	}
	pJob->iRetryResult = (int)xrtCoJoinFor(pJob->pTarget, EXAMPLE_LONG_MS);
	return NULL;
}

/* 两次挂起，只有第一次会被 Join 协程唤醒。 */
typedef struct exampleparkjob {
	int iForResult;
	int iRetryResult;
} exampleparkjob;

static ptr exampleCoParker(ptr pData)
{
	exampleparkjob* pJob = (exampleparkjob*)pData;

	pJob->iForResult = (int)xrtCoParkFor(EXAMPLE_LONG_MS);
	pJob->iRetryResult = (int)xrtCoParkFor(EXAMPLE_SHORT_MS);
	return NULL;
}

/* 自动复位事件先消费预置信号，再分别等待两次 Set。 */
typedef struct exampleevt {
	xcoevent* pAuto;
	int iWoken;
} exampleevt;

static ptr exampleCoWaiter(ptr pData)
{
	exampleevt* pJob = (exampleevt*)pData;

	if ( xrtCoEventTryAwait(pJob->pAuto) == XWAIT_OK ) {
		pJob->iWoken = pJob->iWoken + 1;
	}
	if ( xrtCoEventAwaitFor(pJob->pAuto, EXAMPLE_LONG_MS) ==
		XWAIT_OK ) {
		pJob->iWoken = pJob->iWoken + 1;
	}
	if ( xrtCoEventAwait(pJob->pAuto) == XWAIT_OK ) {
		pJob->iWoken = pJob->iWoken + 1;
	}
	return NULL;
}

int main(void)
{
	xcosched* pStep = NULL;
	xcosched* pSched = NULL;
	xcoro* pLife = NULL;
	xcoro* pJoiner = NULL;
	xcoro* pParker = NULL;
	xcoro* pWaiter = NULL;
	xcoevent* pAuto = NULL;
	examplelife Life;
	examplejoin Join;
	exampleparkjob Park;
	exampleevt Evt;
	int iResult = 1;

	memset(&Life, 0, sizeof(Life));
	memset(&Join, 0, sizeof(Join));
	memset(&Park, 0, sizeof(Park));
	memset(&Evt, 0, sizeof(Evt));

	/* ---- 单步调度：CreateLimit/Step/PollFor/Alive ---- */
	pStep = xrtCoSchedCreateLimit(16u);
	if ( (pStep == NULL) ||
		!xrtCoSchedPost(pStep, examplePostProc, NULL) ||
		(xrtCoSchedAlive(pStep) != 0u) ||
		(xrtCoSchedStep(pStep) != XWAIT_OK) ||
		!xrtCoSchedPost(pStep, examplePostProc, NULL) ||
		(xrtCoSchedPollFor(pStep, EXAMPLE_LONG_MS) !=
			XWAIT_OK) ||
		(xrtCoSchedPollFor(pStep, 0) != XWAIT_CLOSED) ||
		!xrtCoSchedDestroy(pStep) ) {
		goto Cleanup;
	}
	pStep = NULL;
	printf("coroutine: step-mode poll=ok/closed alive=0\n");

	/* ---- 生命周期：协程内自省 + 主线程终态核对 ---- */
	pSched = xrtCoSchedCreate();
	if ( (pSched == NULL) ||
		(xrtCoSchedCurrent() != NULL) ) {  /* 主线程无调度器 */
		goto Cleanup;
	}
	pLife = xrtCoSpawn(pSched, exampleCoLife, &Life, NULL);
	if ( (pLife == NULL) || !xrtCoSchedRun(pSched) ) {
		goto Cleanup;
	}
	if ( (Life.iRunning != 1) || (Life.iStopping != 0) ||
		(Life.pToken == NULL) || (Life.sBackend == NULL) ||
		(Life.pSched != pSched) ||
		(xrtCoState(pLife) != XCORO_DONE) ||
		(xrtCoTerm(pLife) != XCORO_TERM_RETURNED) ||
		(xrtCoError(pLife) != NULL) ||
		(xrtCoResult(pLife) != (ptr)1) ) {
		goto Cleanup;
	}
	printf("coroutine: lifecycle term=1 backend=%s\n",
		Life.sBackend);
	xrtCoDestroy(pLife);
	pLife = NULL;

	/* 目标先挂起，Join 超时后才会发出 Wake。 */
	pParker = xrtCoSpawn(pSched, exampleCoParker, &Park, NULL);
	if ( pParker == NULL ) goto Cleanup;
	Join.pTarget = pParker;
	pJoiner = xrtCoSpawn(pSched, exampleCoJoiner, &Join, NULL);
	if ( (pJoiner == NULL) || !xrtCoSchedRun(pSched) ) {
		goto Cleanup;
	}
	if ( (Join.iForResult != XWAIT_TIMEOUT) ||
		(Join.iRetryResult != XWAIT_OK) ||
		(Park.iForResult != XWAIT_OK) ||
		(Park.iRetryResult != XWAIT_TIMEOUT) ) {
		goto Cleanup;
	}
	printf("coroutine: join first=%d retry=%d park-wake=%d"
		" park-timeout=%d\n",
		Join.iForResult, Join.iRetryResult, Park.iForResult,
		Park.iRetryResult);
	xrtCoDestroy(pJoiner);
	pJoiner = NULL;
	xrtCoDestroy(pParker);
	pParker = NULL;

	/* ---- 事件族：预置位 Try 消费 + 双 Set + Reset ---- */
	pAuto = xrtCoEventCreate(false, false);
	if ( (pAuto == NULL) || !xrtCoEventSet(pAuto) ) {
		goto Cleanup;  /* 预置位供 TryAwait 立即消费 */
	}
	Evt.pAuto = pAuto;
	pWaiter = xrtCoSpawn(pSched, exampleCoWaiter, &Evt, NULL);
	/* 每一步都让等待者消费一次信号，防止连续 Set 被合并。 */
	if ( (pWaiter == NULL) || (xrtCoSchedStep(pSched) != XWAIT_OK) ||
		(Evt.iWoken != 1) || !xrtCoEventSet(pAuto) ||
		(xrtCoSchedStep(pSched) != XWAIT_OK) ||
		(Evt.iWoken != 2) || !xrtCoEventSet(pAuto) ||
		!xrtCoSchedRun(pSched) || (Evt.iWoken != 3) ||
		!xrtCoEventReset(pAuto) ||
		!xrtCoEventDestroy(pAuto) ) {
		goto Cleanup;
	}
	pAuto = NULL;
	printf("coroutine: events try/for/await = 3 woken=%d\n",
		Evt.iWoken);
	xrtCoDestroy(pWaiter);
	pWaiter = NULL;

	/* ---- PostOwned：受理后析构恰好一次 ---- */
	g_Destroyed = 0;
	if ( !xrtCoSchedPostOwned(pSched, examplePostProc, (ptr)7,
			examplePostDestroy) ||
		!xrtCoSchedRun(pSched) ||
		(g_Destroyed != 1) ) {
		goto Cleanup;
	}
	printf("coroutine: post-owned destroyed=%d\n", g_Destroyed);
	iResult = 0;

Cleanup:
	xrtCoDestroy(pLife);
	xrtCoDestroy(pJoiner);
	xrtCoDestroy(pParker);
	xrtCoDestroy(pWaiter);
	if ( pAuto != NULL ) {
		(void)xrtCoEventDestroy(pAuto);
	}
	if ( pSched != NULL ) {
		xrtCoSchedDestroy(pSched);
		xrtCoThreadDetach();
	}
	if ( pStep != NULL ) {
		xrtCoSchedDestroy(pStep);
	}
	return iResult;
}
