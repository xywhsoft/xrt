#include "../test.h"



/* 仅在指定阶段拒绝新块，允许沿用同一标记重试。 */
static bool fail;
static size_t calls;

static ptr allocate(ptr context, size_t size)
{
	(void)context;
	++calls;
	return fail ? NULL : malloc(size);
}

static ptr resize(ptr context, ptr data, size_t size)
{
	(void)context;
	++calls;
	return fail ? NULL : realloc(data, size);
}

static void release(ptr context, ptr data)
{
	(void)context;
	free(data);
}



/* 从子层独立大块提升到常规块或独立大块，父层已有数据不变。 */
static void testPromote(bool string, size_t size)
{
	xtemparena arena;
	xtempconfig config = { 64, 128, 512 };
	xtempmark parent, child;
	char *prefix, *data, *result;

	testRequire(xrtTempInit(&arena, &config), "init");
	parent = xrtTempBegin(&arena);
	prefix = xrtTempStr(&arena, XRT_STR_LITERAL("keep"));
	child = xrtTempBegin(&arena);
	data = (char*)xrtTempAlloc(&arena, 256);
	testRequire(prefix && data, "fixture");
	memset(data, 'q', 256);
	fail = true;
	testRequire(!xrtTempEndDup(&parent, data, size) && xrtErrorKind(xrtGetError()) == XERR_STATE,
		"reject non-current mark before reserving");
	xrtClearError();
	result = string ? xrtTempEndStr(&child, (xstrview){ data, size }) :
		(char*)xrtTempEndDup(&child, data, size);
	fail = false;
	testRequire(!result && xrtErrorKind(xrtGetError()) == XERR_MEMORY && child.Active &&
		arena.ActiveScopeId == child.Id && arena.ScopeDepth == 2 && arena.CurrentBytes == 272 &&
		data[0] == 'q' && data[size - 1] == 'q', "OOM must preserve source and scope");
	xrtClearError();
	calls = 0;
	result = string ? xrtTempEndStr(&child, (xstrview){ data, size }) :
		(char*)xrtTempEndDup(&child, data, size);
	testRequire(result && calls == 1 && !child.Active && arena.ScopeDepth == 1 &&
		arena.ActiveScopeId == parent.Id && strcmp(prefix, "keep") == 0 &&
		result[0] == 'q' && result[size - 1] == 'q' && (!string || result[size] == 0),
		"retry must copy directly into the parent");
	testRequire(xrtTempEnd(&parent) && !arena.CurrentBytes && !arena.Spill, "release parent");
	xrtTempUnit(&arena);
}



int main(void)
{
	xallocator allocator = { .Alloc = allocate, .Realloc = resize, .Free = release };
	xtemparena arena = { 0 };
	xtempmark mark;
	char *src, *dst;

	testRequire(xrtSetAllocator(&allocator), "install allocator");
	testPromote(false, 80);
	testPromote(true, 80);
	testPromote(false, 256);
	testPromote(true, 256);
	mark = xrtTempBegin(&arena);
	src = xrtTempStr(&arena, XRT_STR_LITERAL("xoverlap"));
	testRequire(src != NULL, "overlap fixture");
	fail = true;
	testRequire(!xrtTempEndStr(&mark, (xstrview){ src, SIZE_MAX }) &&
		xrtErrorKind(xrtGetError()) == XERR_RANGE && mark.Active, "size overflow");
	xrtClearError();
	dst = xrtTempEndStr(&mark, (xstrview){ src + 1, 7 });
	testRequire(dst && strcmp(dst, "overlap") == 0 && !mark.Active &&
		arena.CurrentBytes == 16, "overlapping promotion without allocation");
	xrtTempUnit(&arena);
	printf("[PASS] temp_promote_oom\n");
	return 0;
}
