#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

static unsigned iAttempt, iFailAt, iOutstanding;

/* 依次模拟每个线程创建失败，检查示例退出前是否等完已启动的线程。 */
static xthread* testCreate(xthreadproc Proc, ptr pArg, size_t iStack)
{
	xthread* pThread;

	if ( ++iAttempt == iFailAt ) return NULL;
	pThread = xrtThreadCreate(Proc, pArg, iStack);
	if ( pThread ) ++iOutstanding;
	return pThread;
}

static xwaitresult testWait(xthread* pThread)
{
	xwaitresult Result = xrtThreadWait(pThread);

	if ( Result == XWAIT_OK ) --iOutstanding;
	return Result;
}

#define xrtThreadCreate testCreate
#define xrtThreadWait testWait
#define main queueExample
#include "../../examples/concurrency/queue_tour/main.c"
#undef main
#undef xrtThreadWait
#undef xrtThreadCreate

int main(void)
{
	const unsigned iThreads = 3u * EXAMPLE_THREADS;

	for ( iFailAt = 0; iFailAt <= iThreads; ++iFailAt ) {
		int iExpected = !iFailAt ? 0 : (iFailAt <= EXAMPLE_THREADS ? 10 : 14);

		iAttempt = 0;
		if ( (queueExample() != iExpected) || iOutstanding ||
			(iAttempt != (iFailAt ? iFailAt : iThreads)) ) return 1;
	}
	return 0;
}
