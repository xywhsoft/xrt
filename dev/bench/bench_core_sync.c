/* 单头内部同步诊断。只在独立进程中比较同一负载。 */
#define XRT_MODULE_THREAD
#define XRT_MODULE_ATOMIC
#define XRT_MODULE_TIME
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { READ_REF, PAIR_REF, LOCK, SAMPLES = 256, MAX_THREADS = 16 };
static xatomic32 ready, start;
static volatile int32 refs = 1;
static xrt_spinlock lock;
static uint32 counter;
static double samples[SAMPLES * MAX_THREADS];

typedef struct {
	int op, batch;
	double end;
	double* sample;
} worker;

static double cpuSeconds(void)
{
#if defined(_WIN32) || defined(_WIN64)
	FILETIME created, exited, kernel, user;
	if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) abort();
	return ((kernel.dwHighDateTime + (double)user.dwHighDateTime) * 4294967296.0 +
		kernel.dwLowDateTime + (double)user.dwLowDateTime) * 1e-7;
#else
	return (double)clock() / CLOCKS_PER_SEC;
#endif
}

static int32 run(ptr arg)
{
	worker* w = arg;
	xrtAtomic32FetchAdd(&ready, 1, XMEMORY_RELEASE);
	while (!xrtAtomic32Load(&start, XMEMORY_ACQUIRE)) xrtThreadYield();
	for (int k = 0; k < SAMPLES; ++k) {
		double t = xrtTimer();
		for (int j = 0; j < w->batch; ++j) {
			if (w->op == READ_REF) {
				if (__xrtAtomicRefLoad(&refs) != 1) abort();
			} else if (w->op == PAIR_REF) {
				if (xrtRefRetain(&refs) < 2 || xrtRefRelease(&refs) < 1) abort();
			} else {
				__xrtSpinLock(&lock);
				if (!j) w->sample[k] = xrtTimer() - t;
				++counter;
				__xrtSpinUnlock(&lock);
			}
		}
	}
	w->end = xrtTimer();
	return 0;
}

static int compare(const void* a, const void* b)
{
	double x = *(const double*)a, y = *(const double*)b;
	return (x > y) - (x < y);
}

static void measure(int op, int n)
{
	static const char* names[] = {"read", "pair", "lock"};
	xthread* threads[MAX_THREADS];
	worker workers[MAX_THREADS];
	int batch = (n == 1 ? 8192 : 4096 / n) * (op == READ_REF ? 4 : 1);
	uint32 total = (uint32)(n * SAMPLES * batch);
	counter = 0;
	xrtAtomic32Init(&ready, 0);
	xrtAtomic32Init(&start, 0);
	for (int i = 0; i < n; ++i) {
		workers[i] = (worker){op, batch, 0, &samples[i * SAMPLES]};
		threads[i] = xrtThreadCreate(run, &workers[i], 0);
		if (!threads[i]) abort();
	}
	while (xrtAtomic32Load(&ready, XMEMORY_ACQUIRE) != (uint32)n) xrtThreadYield();
	double cpu = cpuSeconds(), begin = xrtTimer(), end = begin, first = INFINITY;
	xrtAtomic32Store(&start, 1, XMEMORY_RELEASE);
	for (int i = 0; i < n; ++i) {
		if (xrtThreadWait(threads[i]) != XWAIT_OK) abort();
		xrtThreadDestroy(threads[i]);
		if (workers[i].end > end) end = workers[i].end;
		if (workers[i].end < first) first = workers[i].end;
	}
	cpu = cpuSeconds() - cpu;
	if (refs != 1 || (op == LOCK && counter != total) || end <= begin) abort();
	double p99 = 0, worst = 0;
	if (op == LOCK) {
		qsort(samples, n * SAMPLES, sizeof(double), compare);
		p99 = samples[(n * SAMPLES * 99 - 1) / 100];
		worst = samples[n * SAMPLES - 1];
	}
	printf("%s,%d,%u,%.9f,%.9f,%.3f,%.3f,%.3f\n", names[op], n, total, end - begin,
		cpu, p99 * 1e6, worst * 1e6, (end - first) * 1e6);
}

int main(void)
{
	__xrtSpinInit(&lock);
	puts("operation,threads,count,seconds,cpu_seconds,lock_p99_us,lock_max_us,finish_skew_us");
	for (int op = 0; op <= LOCK; ++op) {
		measure(op, 1);
		measure(op, 8);
		measure(op, MAX_THREADS);
	}
	__xrtSpinUnit(&lock);
	return 0;
}
