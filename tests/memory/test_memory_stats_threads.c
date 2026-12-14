#include "../test.h"
#include "../test_thread.h"



#define TEST_MEM_STATS_THREAD_COUNT 4
#define TEST_MEM_STATS_ITERATIONS 10000



/* Cold first allocations must race: do not warm the heap on the main thread.
 * The native atomic barrier does not use XRT allocation or preinitialize it. */
#if defined(_WIN32) || defined(_WIN64)
static volatile LONG testMemColdEntered;
#else
static int testMemColdEntered;
#endif
static void testMemColdStart(void)
{
#if defined(_WIN32) || defined(_WIN64)
    (void)InterlockedIncrement(&testMemColdEntered);
    while(InterlockedCompareExchange(&testMemColdEntered,0,0)!=TEST_MEM_STATS_THREAD_COUNT)testThreadYield();
#else
    (void)__sync_fetch_and_add(&testMemColdEntered,1);
    while(__sync_val_compare_and_swap(&testMemColdEntered,0,0)!=TEST_MEM_STATS_THREAD_COUNT)testThreadYield();
#endif
}

/* 并发执行固定数量的公开内存 API 调用。 */
static int testMemStatsThreadRun(ptr pData)
{
	(void)pData;
	testMemColdStart();
	#if defined(XRT_SINGLE_HEADER) && !defined(__TINYC__)
		if ( __xrtMemStatsSlot != 0 ) return 3;
	#endif

	for ( size_t i = 0; i < TEST_MEM_STATS_ITERATIONS; i++ ) {
		size_t iSize = (i % 1536u) + 1u;
		unsigned char* pMemory = (unsigned char*)xrtMalloc(iSize);

		if ( pMemory == NULL ) {
			return 1;
		}
		pMemory[0] = (unsigned char)i;
		pMemory = (unsigned char*)xrtRealloc(pMemory, iSize + 17u);
		if ( pMemory == NULL ) {
			return 2;
		}
		xrtFree(pMemory);
	}
	#if defined(XRT_SINGLE_HEADER) && !defined(__TINYC__)
		*(uint32*)pData = __xrtMemStatsSlot;
	#endif
	return 0;
}



/* 验证并发槽聚合不会丢失公开 API 计数。 */
int main(void)
{
	testthread arrThread[TEST_MEM_STATS_THREAD_COUNT];
	xmemstats tStats;
	uint32 slots[TEST_MEM_STATS_THREAD_COUNT] = {0};
	uint64 iExpected = TEST_MEM_STATS_THREAD_COUNT * TEST_MEM_STATS_ITERATIONS;

	memset(arrThread, 0, sizeof(arrThread));
	xrtMemStatsEnable(true);
	xrtMemStatsReset();
	for ( int i = 0; i < TEST_MEM_STATS_THREAD_COUNT; i++ ) {
		arrThread[i].Proc = testMemStatsThreadRun;
		arrThread[i].Data = &slots[i];
	}
	testThreadsStart(arrThread, TEST_MEM_STATS_THREAD_COUNT);
	testThreadsJoin(arrThread, TEST_MEM_STATS_THREAD_COUNT);
	for ( int i = 0; i < TEST_MEM_STATS_THREAD_COUNT; i++ ) {
		testRequire(arrThread[i].Result == 0, "memory statistics worker failed");
		#if defined(XRT_SINGLE_HEADER) && !defined(__TINYC__)
			testRequire(slots[i] > 0 && slots[i] <= XRT_MEM_STATS_STRIPE_COUNT, "invalid stats slot");
			for ( int j = 0; j < i; ++j ) testRequire(slots[i] != slots[j], "stats slot collision");
		#endif
	}
	xrtMemStatsGet(&tStats);
	testRequire(tStats.MallocCalls == iExpected, "concurrent malloc calls were lost");
	testRequire(tStats.ReallocCalls == iExpected, "concurrent realloc calls were lost");
	testRequire(tStats.FreeCalls == iExpected, "concurrent free calls were lost");
	testRequire(tStats.BlockAllocCalls >= iExpected, "concurrent block allocations were lost");
	testRequire(tStats.BlockFreeCalls >= iExpected, "concurrent block releases were lost");
	/* 重新启动写入者，快照必须与尺寸类汇总处于同一时点。 */
	testMemColdEntered = 0;
	testThreadsStart(arrThread, TEST_MEM_STATS_THREAD_COUNT);
	for ( unsigned i = 0; i < 200; ++i ) {
		uint64 calls = 0, bytes = 0;
		xrtMemStatsEnable((i & 1u) == 0);
		if ( i % 7 == 0 ) xrtMemStatsReset();
		xrtMemStatsGet(&tStats);
		for ( unsigned j = 0; j < XRT_MEM_STATS_CLASS_COUNT; ++j ) {
			calls += tStats.ClassCalls[j];
			bytes += tStats.ClassBytes[j];
		}
		testRequire(tStats.Enabled == ((i & 1u) == 0) &&
			calls == tStats.PooledAllocCalls && bytes == tStats.PooledAllocBytes,
			"toggle/reset snapshot mixed different epochs");
		testThreadYield();
	}
	testThreadsJoin(arrThread, TEST_MEM_STATS_THREAD_COUNT);
	for ( int i = 0; i < TEST_MEM_STATS_THREAD_COUNT; ++i ) {
		testRequire(arrThread[i].Result == 0, "toggle worker failed");
	}
	xrtMemStatsEnable(false);
	printf("[PASS] memory_stats_threads\n");
	return 0;
}
