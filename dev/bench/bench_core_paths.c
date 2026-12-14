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

int main(int argc, char** argv)
{
	bool smoke = argc == 2 && !strcmp(argv[1], "smoke");
	size_t count = smoke ? 4096 : 65536;
	printf("intmap_count=%zu\n", count);
	integers(count);
	document(smoke ? 3 : 96);
	return 0;
}
