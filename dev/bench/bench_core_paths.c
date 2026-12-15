#define XRT_MODULE_MEMORY_POOL
#define XRT_MODULE_VALUE_COLLECTION
#define XRT_MODULE_TIME
#define XRT_MODULE_JSON_READ
#define XRT_MODULE_JSON_WRITE
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* 计时前创建输入。首次改写克隆时，原映射仍持有全部对象。 */
static void integers(size_t count)
{
	xvalue** items = calloc(count, sizeof(*items));
	xvalue* map = xrtValueIntMap();
	CHECK(items && map);
	for (size_t i = 0; i < count; ++i) {
		items[i] = xrtValueInt((int64)i + 9000);
		CHECK(items[i]);
	}
	double start = xrtTimer();
	for (size_t i = 0; i < count; ++i)
		CHECK(xrtValueIntMapSet(map, (int64)i, items[i]));
	double build = xrtTimer() - start;
	xvalue* copy = xrtValueClone(map);
	CHECK(copy);
	start = xrtTimer();
	CHECK(xrtValueIntMapSet(copy, -1, items[0]));
	double cow = xrtTimer() - start;
	CHECK(xrtValueCount(copy) == count + 1 && !xrtValueIntMapHas(map, -1));
	CHECK(xrtValueIntMapGet(copy, (int64)count - 1) == items[count - 1]);
	xrtValueRelease(copy);

	/* 对 2 的幂规模使用奇数乘数产生固定置换。 */
	start = xrtTimer();
	for (size_t i = 0; i < count; ++i) {
		size_t index = (40503u * i + 19u) & (count - 1);
		xvalue* v = xrtValueIntMapTake(map, (int64)index);
		CHECK(v == items[index]);
		xrtValueRelease(v);
	}
	double take = xrtTimer() - start;
	CHECK(!xrtValueCount(map));
	xrtValueRelease(map);
	for (size_t i = 0; i < count; ++i) xrtValueRelease(items[i]);
	free(items);
	printf("intmap_build=%.3f\nintmap_first_write=%.3f\nintmap_take=%.3f\n",
		1e6 * build, 1e6 * cow, 1e6 * take);
}

/* 共享数组首次写入及 Set 清空再填。计时外保留原始值用于核对。 */
static void shared(size_t count)
{
	xvalue *array = xrtValueArray(), *set = xrtValueSet(), *copy;
	CHECK(array && set && xrtValueReserve(array, count) && xrtValueReserve(set, count));
	for (size_t i = 0; i < count; ++i) {
		CHECK(xrtValueArrayAppendNew(array, xrtValueInt((int64)i)));
		CHECK(xrtValueSetAdd(set, xrtValueArrayGet(array, i)));
	}
	copy = xrtValueClone(array);
	CHECK(copy);
	double start = xrtTimer();
	CHECK(xrtValueArrayAppend(copy, xrtValueNull()));
	double first = xrtTimer() - start;
	CHECK(xrtValueCount(copy) == count + 1 && xrtValueCount(array) == count);
	for (size_t i = 0; i < count; ++i)
		CHECK(xrtValueArrayGet(copy, i) == xrtValueArrayGet(array, i));
	xrtValueRelease(copy);

	start = xrtTimer();
	copy = xrtValueClone(set);
	CHECK(copy && xrtValueClear(copy) && !xrtValueCount(copy));
	for (size_t i = 0; i < count; ++i)
		CHECK(xrtValueSetAdd(copy, xrtValueArrayGet(array, i)));
	CHECK(xrtValueCount(copy) == count);
	xrtValueRelease(copy);
	double refill = xrtTimer() - start;
	CHECK(xrtValueCount(set) == count && xrtValueSetHas(set, xrtValueArrayGet(array, count - 1)));
	xrtValueRelease(set);
	xrtValueRelease(array);
	printf("shared_count=%zu\narray_first_write=%.3f\nset_refill=%.3f\n", count, first * 1e6, refill * 1e6);
}

/* 公开 Take 输出到栈上，分别报告建表时间，避免快路径掩盖插入成本。 */
static void external(size_t count)
{
	xmap map;
	xset set;
	uint64 key, out;
	xbytesview view = { (cbytes)&key, sizeof(key) };
	CHECK(xrtMapInit(&map, sizeof(out)) && xrtSetInit(&set, sizeof(key)));
	CHECK(xrtMapReserve(&map, count) && xrtSetReserve(&set, count));
	double start = xrtTimer();
	for (key = 0; key < count; ++key) CHECK(xrtMapSet(&map, view, &key));
	double mapBuild = xrtTimer() - start;
	start = xrtTimer();
	for (key = 0; key < count; ++key) CHECK(xrtSetAdd(&set, &key));
	double setBuild = xrtTimer() - start;
	start = xrtTimer();
	for (key = 0; key < count; ++key) CHECK(xrtMapTake(&map, view, &out) && out == key);
	double mapTake = xrtTimer() - start;
	start = xrtTimer();
	for (key = 0; key < count; ++key) CHECK(xrtSetTake(&set, &key, &out) && out == key);
	double setTake = xrtTimer() - start;
	CHECK(!xrtMapCount(&map) && !xrtSetCount(&set));
	xrtMapUnit(&map);
	xrtSetUnit(&set);
	printf("take_count=%zu\nmap_build=%.3f\nset_build=%.3f\nmap_take=%.3f\nset_take=%.3f\n",
		count, mapBuild * 1e6, setBuild * 1e6, mapTake * 1e6, setTake * 1e6);
}

/* 检查每次写出的完整字节，长度包含在工作负载事实中。 */
static void document(unsigned runs)
{
	char text[40960];
	size_t used = 0;
	for (unsigned i = 0; i < 2048; ++i) {
		int n = snprintf(text + used, sizeof(text) - used, "%c\"%08u\":%u", i ? ',' : '{', i, i);
		CHECK(n > 0 && (size_t)n < sizeof(text) - used);
		used += (size_t)n;
	}
	text[used++] = '}';
	xstrview input = {text, used};
	xvalue* fixture = xrtJsonParse(input);
	CHECK(fixture);
	double start = xrtTimer();
	for (unsigned i = 0; i < runs; ++i) {
		xvalue* v = xrtJsonParse(input);
		CHECK(v && xrtValueCount(v) == 2048);
		xrtValueRelease(v);
	}
	double read = xrtTimer() - start;
	start = xrtTimer();
	for (unsigned i = 0; i < runs; ++i) {
		size_t size;
		str s = xrtJsonStringify(fixture, false, &size);
		CHECK(s && size == used && !memcmp(s, text, used) && !s[size]);
		xrtFree(s);
	}
	double write = xrtTimer() - start;
	xrtValueRelease(fixture);
	printf("json_bytes=%zu\njson_read=%.3f\njson_write=%.3f\n", used,
		1e6 * read / runs, 1e6 * write / runs);
}

/* 建池不计时，置换释放 1 KiB 对象并校验首字节，检查默认空页保留策略。 */
static void pages(size_t count)
{
	xmempool pool;
	bytes* data = calloc(count, sizeof(*data));
	CHECK(data && xrtMemPoolInit(&pool, 0));
	for (size_t i = 0; i < count; ++i) {
		data[i] = xrtMemPoolAlloc(&pool, 1024);
		CHECK(data[i]);
		data[i][0] = (uint8)i;
	}
	size_t before = pool.PageCount;
	double start = xrtTimer();
	for (size_t i = 0; i < count; ++i) {
		size_t j = (40503u * i + 19u) & (count - 1);
		CHECK(data[j][0] == (uint8)j && xrtMemPoolFree(&pool, data[j]));
	}
	double elapsed = xrtTimer() - start;
	CHECK(!pool.LiveCount && !pool.LiveBytes && pool.PageCount == 1 &&
		xrtMemPoolTrim(&pool, 0) == 1 && !pool.PageCount);
	xrtMemPoolUnit(&pool);
	free(data);
	printf("mempool_pages=%zu\nmempool_free=%.3f\n", before, elapsed * 1e6);
}

/* 计时预留空数组上的连续追加，结束后核对容量和每个元素的身份。 */
static void extend(size_t batches)
{
	xvalue* target = xrtValueArray();
	xvalue* source = xrtValueArray();
	CHECK(target && source && xrtValueReserve(target, batches * 64));
	for (size_t i = 0; i < 64; ++i)
		CHECK(xrtValueArrayAppendNew(source, xrtValueInt((int64)i + 1000)));
	size_t capacity = xrtValueCapacity(target);
	double start = xrtTimer();
	for (size_t i = 0; i < batches; ++i) CHECK(xrtValueArrayExtend(target, source));
	double elapsed = xrtTimer() - start;
	CHECK(xrtValueCount(target) == batches * 64 && xrtValueCount(source) == 64 &&
		xrtValueCapacity(target) == capacity);
	for (size_t i = 0; i < batches * 64; ++i)
		CHECK(xrtValueArrayGet(target, i) == xrtValueArrayGet(source, i % 64));
	xrtValueRelease(source);
	xrtValueRelease(target);
	printf("extend_batches=%zu\narray_extend=%.3f\n", batches, elapsed * 1e6);
}

int main(int argc, char** argv)
{
	bool smoke = argc == 2 && !strcmp(argv[1], "smoke");
	size_t count = smoke ? 4096 : 65536;
	printf("intmap_count=%zu\n", count);
	integers(count);
	shared(count / 4);
	external(count / 8);
	document(smoke ? 3 : 96);
	pages(count);
	extend(count / 512);
	return 0;
}
