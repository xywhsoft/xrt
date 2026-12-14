#define XRT_MODULE_TIME
#define XRT_MODULE_ATOMIC
#define XRT_MODULE_THREAD
#define XRT_MODULE_MEMORY_STATS
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum { THREADS = 8, BATCH = 256, SAMPLES = 512 };
static xatomic32 ready, start, done, stop, closeWorkers;
static ptr batch[BATCH];
static unsigned loops;
static bool mixed, sampling;

static void waitFor(xatomic32* p, unsigned n)
{
	while (xrtAtomic32Load(p, XMEMORY_ACQUIRE) != n) xrtThreadYield();
}

static void join(xthread* t)
{
	CHECK(xrtThreadWait(t) == XWAIT_OK);
	xrtThreadDestroy(t);
}

/* 一批内只有一个所有者。接收方核对每个字节后跨线程释放。 */
static int32 consumer(ptr unused)
{
	(void)unused;
	xrtAtomic32Store(&ready, 1, XMEMORY_RELEASE);
	for (unsigned i = 0; i < loops; ++i) {
		waitFor(&start, 1);
		for (unsigned j = 0; j < BATCH; ++j) {
			CHECK(*(uint8*)batch[j] == (uint8)(i + j));
			xrtFree(batch[j]);
		}
		xrtAtomic32Store(&start, 0, XMEMORY_RELEASE);
	}
	return 0;
}

static void handoff(void)
{
	xrtAtomic32Init(&ready, 0);
	xrtAtomic32Init(&start, 0);
	xthread* t = xrtThreadCreate(consumer, NULL, 0);
	CHECK(t);
	waitFor(&ready, 1);
	double begin = xrtTimer();
	for (unsigned i = 0; i < loops; ++i) {
		for (unsigned j = 0; j < BATCH; ++j) {
			batch[j] = xrtMalloc(64);
			CHECK(batch[j]);
			*(uint8*)batch[j] = (uint8)(i + j);
		}
		xrtAtomic32Store(&start, 1, XMEMORY_RELEASE);
		waitFor(&start, 0);
	}
	double elapsed = xrtTimer() - begin;
	join(t);
	printf("handoff=%.0f\n", (double)loops * BATCH / elapsed);
}

static int32 record(ptr arg)
{
	unsigned phase = *(unsigned*)arg;
	xrtAtomic32FetchAdd(&ready, 1, XMEMORY_RELEASE);
	waitFor(&start, 1);
	unsigned count = 0;
	do {
		for (unsigned j = 0; j < 64; ++j) {
			size_t size = mixed ? ((j + phase) % 64 + 1) * 16 : 64;
			ptr p = xrtMalloc(size);
			CHECK(p);
			xrtFree(p);
		}
		++count;
	} while (sampling ? !xrtAtomic32Load(&stop, XMEMORY_ACQUIRE) : count < loops);
	*(unsigned*)arg = count;
	xrtAtomic32FetchAdd(&done, 1, XMEMORY_ACQ_REL);
	waitFor(&closeWorkers, 1);
	return 0;
}

static void checkSnapshot(const xmemstats* s)
{
	uint64 calls = 0, total = 0;
	for (unsigned i = 0; i < XRT_MEM_STATS_CLASS_COUNT; ++i) {
		calls += s->ClassCalls[i];
		total += s->ClassBytes[i];
	}
	CHECK(s->PooledAllocCalls == calls && s->PooledAllocBytes == total);
}

static int compare(const void* a, const void* b)
{
	double x = *(const double*)a, y = *(const double*)b;
	return (x > y) - (x < y);
}

static void statistics(bool rotate, bool sample)
{
	xthread* threads[THREADS];
	unsigned counts[THREADS];
	double samples[SAMPLES];
	xmemstats s;
	mixed = rotate;
	sampling = sample;
	xrtAtomic32Init(&ready, 0);
	xrtAtomic32Init(&start, 0);
	xrtAtomic32Init(&stop, 0);
	xrtAtomic32Init(&done, 0);
	xrtAtomic32Init(&closeWorkers, 0);
	for (unsigned i = 0; i < THREADS; ++i) {
		counts[i] = i * 7;
		threads[i] = xrtThreadCreate(record, &counts[i], 0);
		CHECK(threads[i]);
	}
	waitFor(&ready, THREADS);
	xrtMemStatsEnable(true);
	xrtMemStatsReset();
	double begin = xrtTimer();
	xrtAtomic32Store(&start, 1, XMEMORY_RELEASE);
	if (sample) {
		while (xrtTimer() - begin < 0.003) xrtThreadYield();
		for (unsigned i = 0; i < SAMPLES; ++i) {
			double a = xrtTimer();
			xrtMemStatsGet(&s);
			samples[i] = (xrtTimer() - a) * 1e6;
			checkSnapshot(&s);
		}
		xrtAtomic32Store(&stop, 1, XMEMORY_RELEASE);
	}
	waitFor(&done, THREADS);
	double elapsed = xrtTimer() - begin;
	xrtMemStatsGet(&s);
	checkSnapshot(&s);
	xrtMemStatsEnable(false);
	xrtAtomic32Store(&closeWorkers, 1, XMEMORY_RELEASE);
	uint64 total = 0;
	for (unsigned i = 0; i < THREADS; ++i) {
		join(threads[i]);
		total += (uint64)counts[i] * 64;
	}
	CHECK(s.MallocCalls == total && s.FreeCalls == total && s.PooledAllocCalls == total);
	for (unsigned i = 0; i < 64; ++i) {
		uint64 n = rotate ? total / 64 : (i == 3 ? total : 0);
		CHECK(s.ClassCalls[i] == n && s.ClassBytes[i] == n * (i + 1) * 16);
	}
	const char* name = rotate ? "mixed" : "same";
	if (sample) {
		qsort(samples, SAMPLES, sizeof(double), compare);
		printf("p99_%s=%.3f\n", name, samples[(SAMPLES * 99 - 1) / 100]);
	} else {
		printf("stats_%s=%.0f\n", name, (double)total / elapsed);
	}
}

int main(int argc, char** argv)
{
	loops = argc == 2 && !strcmp(argv[1], "smoke") ? 64 : 2048;
	printf("loops=%u\n", loops);
	handoff();
	statistics(false, false);
	statistics(true, false);
	statistics(false, true);
	statistics(true, true);
	return 0;
}
