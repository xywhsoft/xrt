#define XRT_MODULE_THREAD
#define XRT_MODULE_ATOMIC
#define XRT_MODULE_TIME
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#include <stdio.h>
#include <time.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s failed\n", #expr); exit(1); } } while (0)

/* 每个线程完成同样的工作，记录所有分配对的延迟和最慢线程完成时间。 */
#define OPS 32768
#define THREADS 16
static xallocationbudget* budget;
static xatomic32 ready, start;
static double samples[THREADS * OPS], finish[THREADS];

static double cpu(void)
{
#if defined(_WIN32) || defined(_WIN64)
	FILETIME c, e, k, u;
	CHECK(GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u));
	return (((uint64)k.dwHighDateTime << 32) + k.dwLowDateTime +
		((uint64)u.dwHighDateTime << 32) + u.dwLowDateTime) * 1e-7;
#else
	return (double)clock() / CLOCKS_PER_SEC;
#endif
}

static int compare(const void* a, const void* b)
{
	double x = *(const double*)a, y = *(const double*)b;
	return (x > y) - (x < y);
}

static int32 run(ptr arg)
{
	size_t id = (size_t)(uintptr_t)arg;
	xallocationscope scope = {0};
	CHECK(xrtAllocationBudgetEnter(budget, &scope));
	xrtAtomic32FetchAdd(&ready, 1, XMEMORY_RELEASE);
	while (!xrtAtomic32Load(&start, XMEMORY_ACQUIRE)) xrtThreadYield();
	for (unsigned i = 0; i < OPS; ++i) {
		double t = xrtTimer();
		ptr p = xrtMalloc(64);
		CHECK(p);
		*(volatile unsigned char*)p = (unsigned char)i;
		xrtFree(p);
		samples[id * OPS + i] = (xrtTimer() - t) * 1e6;
		if (!(i % 256)) {
			xallocationbudgetinfo info = {0};
			info.Size = sizeof(info);
			CHECK(xrtAllocationBudgetInfo(budget, &info));
			CHECK(info.LiveCount * 64 == info.LiveBytes && info.LiveBytes <= info.PeakBytes &&
				info.PeakBytes <= info.Limit && !info.Rejections);
		}
	}
	finish[id] = xrtTimer();
	CHECK(xrtAllocationBudgetLeave(&scope));
	return 0;
}

int main(void)
{
	for (unsigned n = 1; n <= THREADS; n *= 2) {
		xthread* handles[THREADS];
		xrtAtomic32Init(&ready, 0);
		xrtAtomic32Init(&start, 0);
		CHECK(xrtAllocationBudgetCreate(64 * n, &budget));
		for (unsigned i = 0; i < n; ++i) {
			handles[i] = xrtThreadCreate(run, (ptr)(uintptr_t)i, 0);
			CHECK(handles[i]);
		}
		while (xrtAtomic32Load(&ready, XMEMORY_ACQUIRE) != n) xrtThreadYield();
		double used = cpu(), begin = xrtTimer();
		xrtAtomic32Store(&start, 1, XMEMORY_RELEASE);
		for (unsigned i = 0; i < n; ++i) {
			CHECK(xrtThreadWait(handles[i]) == XWAIT_OK);
			xrtThreadDestroy(handles[i]);
		}
		used = cpu() - used;
		xallocationbudgetinfo info = {0};
		info.Size = sizeof(info);
		CHECK(xrtAllocationBudgetInfo(budget, &info) && !info.LiveCount && !info.LiveBytes);
		xrtAllocationBudgetFree(budget);
		qsort(finish, n, sizeof(double), compare);
		qsort(samples, n * OPS, sizeof(double), compare);
		printf("cpu_ms_%u=%.3f\np99_us_%u=%.3f\nmax_us_%u=%.3f\nslow_ms_%u=%.3f\n",
			n, used * 1000, n, samples[n * OPS * 99 / 100], n, samples[n * OPS - 1],
			n, (finish[n-1] - begin) * 1000);
	}
	return 0;
}
