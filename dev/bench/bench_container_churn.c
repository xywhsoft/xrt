#define XRT_MODULE_TIME
#define XRT_MODULE_VALUE_CONTAINER
#define XRT_MODULE_POOL
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s failed\n", #expr); exit(1); } } while (0)

/* 不计构建成本。每个键都必须移交原对象，且只移交一次。 */
static double drain(size_t n, bool set)
{
	xvalue** items = calloc(n, sizeof(*items));
	CHECK(items);
	for (size_t i = 0; i < n; ++i) {
		items[i] = xrtValueInt((int64)i);
		CHECK(items[i]);
	}
	size_t passes = n < 2048 ? 65536 / n : 8192 / n;
	double elapsed = 0;
	for (size_t j = 0; j < passes; ++j) {
		xvalue* value = set ? xrtValueSet() : xrtValueObject();
		CHECK(value && xrtValueReserve(value, n));
		for (uint64 i = 0; i < n; ++i) {
			xstrview key = {(const char*)&i, sizeof(i)};
			CHECK(set ? xrtValueSetAdd(value, items[i]) : xrtValueObjectSet(value, key, items[i]));
		}
		CHECK(xrtValueCount(value) == n);
		double start = xrtTimer();
		for (uint64 i = 0; i < n; ++i) {
			xstrview key = {(const char*)&i, sizeof(i)};
			xvalue* item = set ? xrtValueSetTake(value, items[i]) : xrtValueObjectTake(value, key);
			int64 number;
			CHECK(item == items[i] && xrtValueGetInt(item, &number) && number == (int64)i);
			xrtValueRelease(item);
		}
		elapsed += xrtTimer() - start;
		CHECK(!xrtValueCount(value));
		xrtValueRelease(value);
	}
	for (size_t i = 0; i < n; ++i) xrtValueRelease(items[i]);
	free(items);
	return elapsed * 1e6 / passes;
}

static double trimOnce(size_t pages, double* build)
{
	xpool pool;
	CHECK(xrtPoolInitLayout(&pool, 64, 16, 8));
	xrtPoolSetRetain(&pool, pages);
	double start = xrtTimer();
	for (size_t i = 0; i < pages * 8; ++i) CHECK(xrtPoolAlloc(&pool));
	*build += xrtTimer() - start;
	CHECK(pool.PageCount == pages && pool.LiveCount == pages * 8);
	xrtPoolReset(&pool);
	CHECK(pool.EmptyPages == pages);
	start = xrtTimer();
	size_t freed = xrtPoolTrim(&pool, 0);
	double elapsed = xrtTimer() - start;
	CHECK(freed == pages && !pool.PageCount);
	xrtPoolUnit(&pool);
	return elapsed * 1e6;
}

int main(void)
{
	for (size_t n = 128; n <= 8192; n *= 4) {
		printf("object_%zu=%.3f\n", n, drain(n, false));
		printf("set_%zu=%.3f\n", n, drain(n, true));
		size_t passes = 32768 / n;
		double elapsed = 0, build = 0;
		for (size_t i = 0; i < passes; ++i) elapsed += trimOnce(n, &build);
		printf("pool_build_%zu=%.3f\n", n, build * 1e6 / passes);
		printf("trim_%zu=%.3f\n", n, elapsed / passes);
	}
	return 0;
}
