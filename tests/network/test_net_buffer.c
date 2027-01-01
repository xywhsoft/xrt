#include "../test.h"
#include "../../src/internal/xrt_net_buffer.h"



/* 外部引用释放过程必须恰好执行一次。 */
static void testNetBufRelease(ptr pContext, cbytes pData, size_t iSize)
{
	size_t* pCount = (size_t*)pContext;

	testRequire(pData != NULL, "buffer release received null data");
	testRequire(iSize != 0, "buffer release received zero size");
	(*pCount)++;
}



typedef struct testnetbufreentrant {
	xnetbuf* Buffer;
	size_t Released;
} testnetbufreentrant;



/* 最后一个引用块离链时，释放回调应能立即向同一缓冲追加新块。 */
static void testNetBufReentrantRelease(
	ptr pContext,
	cbytes pData,
	size_t iSize
)
{
	testnetbufreentrant* pTest = (testnetbufreentrant*)pContext;

	testRequire((pData != NULL) && (iSize == 3),
		"reentrant buffer release arguments mismatch");
	testRequire(xrtNetBufEmpty(pTest->Buffer) && !pTest->Buffer->Head && !pTest->Buffer->Tail &&
		!pTest->Buffer->Blocks && !pTest->Buffer->Reserved, "release saw stale chain");
	pTest->Released++;
	testRequire(xrtNetBufAppend(pTest->Buffer, "next", 4),
		"reentrant buffer append failed");
}



/* 继承旧版 Append、Peek、Find 和 Consume 的基础行为。 */
static void testNetBufBasics(void)
{
	xnetbuf Buffer;
	xnetspan Span = { (cbytes)"dirty", 5 };
	char sOutput[16] = { 0 };

	testRequire(xrtNetBufInit(&Buffer, NULL), "buffer init failed");
	testRequire(xrtNetBufEmpty(&Buffer) &&
		(xrtNetBufSize(&Buffer) == 0) &&
		(xrtNetBufSpanCount(&Buffer) == 0),
		"new buffer is not empty");
	testRequire(!xrtNetBufFront(&Buffer, &Span) &&
		(Span.Data == NULL) && (Span.Size == 0),
		"empty buffer published a front span");
	testRequire(xrtNetBufAppend(&Buffer, "hello", 5),
		"small buffer append failed");
	testRequire((xrtNetBufSize(&Buffer) == 5) &&
		(xrtNetBufFind(&Buffer, 'l', 0) == 2),
		"small buffer query mismatch");
	testRequire(xrtNetBufPeek(&Buffer, 0, sOutput, sizeof(sOutput)) == 5,
		"small buffer peek length mismatch");
	testRequire(memcmp(sOutput, "hello", 5) == 0,
		"small buffer peek data mismatch");
	testRequire(xrtNetBufConsume(&Buffer, 2) == 2,
		"small buffer consume count mismatch");
	memset(sOutput, 0, sizeof(sOutput));
	testRequire(xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 3,
		"small buffer read count mismatch");
	testRequire(memcmp(sOutput, "llo", 3) == 0,
		"small buffer read data mismatch");
	testRequire(xrtNetBufEmpty(&Buffer),
		"fully read buffer is not empty");
	xrtNetBufClear(&Buffer);
}



/* 多 Span 查询和跨块读取必须保留旧 Chain 的协议解析能力。 */
static void testNetBufSpans(void)
{
	xnetbuf Buffer;
	xnetspan Spans[2];
	char aLeft[300];
	char aRight[50];
	char sOutput[8];

	memset(aLeft, 'A', sizeof(aLeft));
	memset(aRight, 'B', sizeof(aRight));
	testRequire(xrtNetBufInit(&Buffer, NULL), "span buffer init failed");
	testRequire(xrtNetBufAppendBorrow(&Buffer, aLeft, sizeof(aLeft)) &&
		xrtNetBufAppendBorrow(&Buffer, aRight, sizeof(aRight)),
		"borrowed span append failed");
	testRequire((xrtNetBufSize(&Buffer) == 350) &&
		(xrtNetBufSpanCount(&Buffer) == 2),
		"multi-span buffer shape mismatch");
	testRequire(xrtNetBufSpans(&Buffer, Spans, 2) == 2,
		"multi-span extraction failed");
	testRequire((Spans[0].Data == (cbytes)aLeft) &&
		(Spans[1].Data == (cbytes)aRight),
		"borrowed spans do not point to source data");
	testRequire(xrtNetBufFind(&Buffer, 'B', 0) == 300,
		"cross-span byte find mismatch");
	testRequire(xrtNetBufPeek(&Buffer, 296, sOutput, sizeof(sOutput)) == 8,
		"cross-span peek length mismatch");
	testRequire(memcmp(sOutput, "AAAABBBB", 8) == 0,
		"cross-span peek data mismatch");
	testRequire(xrtNetBufConsume(&Buffer, 300) == 300,
		"whole first span consume failed");
	testRequire(xrtNetBufFront(&Buffer, &Spans[0]) &&
		(Spans[0].Size == 50) && (Spans[0].Data[0] == 'B'),
		"front span after consume mismatch");
	testRequire(xrtNetBufConsume(&Buffer, 1000) == 50,
		"consume beyond end did not report actual bytes");
	xrtNetBufClear(&Buffer);
}



/* 前插必须保持原有借用块地址不变，并正确更新协议可见字节序列。 */
static void testNetBufPrepend(void)
{
	xnetbuf Buffer;
	xnetspan Spans[2];
	char sPayload[] = "payload";
	char sOutput[16] = { 0 };

	testRequire(xrtNetBufInit(&Buffer, NULL),
		"prepend buffer init failed");
	testRequire(xrtNetBufAppendBorrow(
		&Buffer,
		sPayload,
		strlen(sPayload)
	), "prepend payload append failed");
	testRequire(xrtNetBufPrepend(&Buffer, "head:", 5),
		"buffer prepend failed");
	testRequire((xrtNetBufSize(&Buffer) == 12) &&
		(xrtNetBufSpanCount(&Buffer) == 2),
		"prepend buffer shape mismatch");
	testRequire((xrtNetBufSpans(&Buffer, Spans, 2) == 2) &&
		(Spans[1].Data == (cbytes)sPayload),
		"prepend moved the borrowed payload");
	testRequire((xrtNetBufPeek(
		&Buffer,
		0,
		sOutput,
		sizeof(sOutput)
	) == 12) && (memcmp(sOutput, "head:payload", 12) == 0),
		"prepend contents mismatch");
	testRequire(xrtNetBufPrepend(&Buffer, NULL, 0),
		"empty prepend failed");
	xrtNetBufClear(&Buffer);
}



/* 外部引用在部分消费期间保持存活，最后离开链时释放一次。 */
static void testNetBufOwnership(void)
{
	xnetbuf Buffer;
	char sData[] = "ref-data";
	char sOutput[8] = { 0 };
	size_t iReleased = 0;
	str sTaken;

	testRequire(xrtNetBufInit(&Buffer, NULL), "ownership buffer init failed");
	testRequire(xrtNetBufAppendRef(&Buffer, sData, strlen(sData),
		testNetBufRelease, &iReleased), "reference append failed");
	testRequire(xrtNetBufConsume(&Buffer, 4) == 4,
		"reference partial consume failed");
	testRequire(iReleased == 0,
		"reference release ran before final consumption");
	testRequire(xrtNetBufPeek(&Buffer, 0, sOutput, sizeof(sOutput)) == 4,
		"reference suffix peek failed");
	testRequire(memcmp(sOutput, "data", 4) == 0,
		"reference suffix mismatch");
	xrtNetBufClear(&Buffer);
	testRequire(iReleased == 1,
		"reference release did not run exactly once");

	sTaken = (str)xrtMemDup("owned", 5);
	testRequire(sTaken != NULL, "taken buffer setup allocation failed");
	testRequire(xrtNetBufAppendTake(&Buffer, sTaken, 5),
		"taken buffer append failed");
	xrtNetBufClear(&Buffer);
}



/* 释放回调重入后，头尾、块数和逻辑内容必须已经处于稳定状态。 */
static void testNetBufReleaseAppend(void)
{
	xnetbuf Buffer;
	testnetbufreentrant Test;
	char sOutput[4] = { 0 };
	static const char sOld[] = "old";

	memset(&Test, 0, sizeof(Test));
	Test.Buffer = &Buffer;
	testRequire(xrtNetBufInit(&Buffer, NULL),
		"reentrant buffer init failed");
	testRequire(xrtNetBufAppendRef(
		&Buffer,
		sOld,
		3,
		testNetBufReentrantRelease,
		&Test
	), "reentrant reference append failed");
	testRequire(xrtNetBufConsume(&Buffer, 3) == 3,
		"reentrant reference consume failed");
	testRequire((Test.Released == 1) &&
		(xrtNetBufSize(&Buffer) == 4) &&
		(xrtNetBufSpanCount(&Buffer) == 1),
		"reentrant append left an invalid buffer shape");
	testRequire(xrtNetBufPeek(
		&Buffer,
		0,
		sOutput,
		sizeof(sOutput)
	) == sizeof(sOutput), "reentrant append peek failed");
	testRequire(memcmp(sOutput, "next", sizeof(sOutput)) == 0,
		"reentrant append contents mismatch");

	/* Clear 也必须先分离旧链，再通知外部引用。 */
	testRequire(xrtNetBufAppendRef(&Buffer, sOld, 3, testNetBufReentrantRelease, &Test),
		"clear reentrant reference setup failed");
	xrtNetBufClear(&Buffer);
	testRequire(Test.Released == 2 && xrtNetBufSpanCount(&Buffer) == 1 &&
		xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 4 && !memcmp(sOutput, "next", 4),
		"clear discarded a callback append");
	xrtNetBufClear(&Buffer);
}



/* 跨块消费时，回调看到的应是整个请求完成后的后缀。 */
static void testNetBufPrefixRelease(ptr pContext, cbytes pData, size_t iSize)
{
	xnetbuf* pBuffer = (xnetbuf*)pContext;
	xnetspan Span;

	testRequire(iSize == 2 && !memcmp(pData, "ab", 2) &&
		xrtNetBufFront(pBuffer, &Span) && Span.Size == 2 && !memcmp(Span.Data, "ef", 2) &&
		xrtNetBufPrepend(pBuffer, "X", 1), "release saw a partially consumed prefix");
}



/* 外层 Read 或 Consume 不能继续消费释放回调新写入的数据。 */
static void testNetBufReleasePrepend(void)
{
	xnetbuf Buffer;
	char sOutput[4];

	testRequire(xrtNetBufInit(&Buffer, NULL), "prefix buffer init failed");
	for ( int i = 0; i < 2; i++ ) {
		testRequire(xrtNetBufAppendRef(&Buffer, "ab", 2, testNetBufPrefixRelease, &Buffer) &&
			xrtNetBufAppendBorrow(&Buffer, "cdef", 4), "prefix buffer setup failed");
		if ( i ) {
			testRequire(xrtNetBufRead(&Buffer, sOutput, 4) == 4 && !memcmp(sOutput, "abcd", 4),
				"release changed read result");
		} else {
			testRequire(xrtNetBufConsume(&Buffer, 4) == 4, "prefix consume failed");
		}
		testRequire(xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 3 &&
			!memcmp(sOutput, "Xef", 3) && xrtNetBufEmpty(&Buffer),
			"outer consume removed callback data");
	}
}



/* Pullup 必须只复制分散前缀并保持完整逻辑内容。 */
static void testNetBufPullup(void)
{
	xnetbuf Buffer;
	xnetspan Span;
	char sLeft[] = "header-";
	char sRight[] = "value-body";
	char sAll[32] = { 0 };

	testRequire(xrtNetBufInit(&Buffer, NULL), "pullup buffer init failed");
	testRequire(xrtNetBufAppendBorrow(&Buffer, sLeft, strlen(sLeft)) &&
		xrtNetBufAppendBorrow(&Buffer, sRight, strlen(sRight)),
		"pullup setup append failed");
	testRequire(xrtNetBufPullup(&Buffer, 12, &Span),
		"cross-span pullup failed");
	testRequire((Span.Size == 12) &&
		(memcmp(Span.Data, "header-value", 12) == 0),
		"pullup prefix mismatch");
	testRequire(xrtNetBufPeek(&Buffer, 0, sAll, sizeof(sAll)) == 17,
		"pullup changed logical size");
	testRequire(memcmp(sAll, "header-value-body", 17) == 0,
		"pullup changed logical contents");
	xrtNetBufClear(&Buffer);
}



/* 合并时释放旧块，回调应看到完整输入，也可能立即改变这个输入。 */
static void testNetBufPullupRelease(ptr pContext, cbytes pData, size_t iSize)
{
	xnetbuf* pBuffer = (xnetbuf*)pContext;
	char sInput[6];

	testRequire(iSize == 2 && xrtNetBufPeek(pBuffer, 0, sInput, sizeof(sInput)) == 6 &&
		!memcmp(sInput, pData, 2) && !memcmp(sInput + 2, "cdef", 4),
		"pullup release saw a detached prefix");
	if ( pData[0] == 'a' ) {
		testRequire(xrtNetBufAppend(pBuffer, "!", 1), "pullup callback append failed");
	} else {
		/* 清空后，同一池可能把刚释放的首块用于新数据。 */
		xrtNetBufClear(pBuffer);
		testRequire(xrtNetBufAppend(pBuffer, "new!", 4), "pullup callback refill failed");
	}
}



/* 保留尾部追加，拒绝已被回调替换的前缀。 */
static void testNetBufPullupReentrant(void)
{
	xnetbufpool* pPool = xrtNetBufPoolCreate(NULL);
	xnetbuf Buffer;
	xnetspan Span;
	char sOutput[8];

	testRequire(pPool && xrtNetBufInit(&Buffer, pPool) &&
		xrtNetBufAppendRef(&Buffer, "ab", 2, testNetBufPullupRelease, &Buffer) &&
		xrtNetBufAppendBorrow(&Buffer, "cdef", 4) && xrtNetBufPullup(&Buffer, 4, &Span) &&
		Span.Size == 4 && !memcmp(Span.Data, "abcd", 4) &&
		xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 7 && !memcmp(sOutput, "abcdef!", 7),
		"pullup lost a callback append");
	testRequire(xrtNetBufAppendRef(&Buffer, "xy", 2, testNetBufPullupRelease, &Buffer) &&
		xrtNetBufAppendBorrow(&Buffer, "cdef", 4), "pullup refill setup failed");
	xrtClearError();
	testRequire(!xrtNetBufPullup(&Buffer, 4, &Span) && !Span.Data && !Span.Size &&
		xrtErrorCode(xrtGetError()) == XNET_ERROR_BUFFER_STATE &&
		xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 4 && !memcmp(sOutput, "new!", 4),
		"pullup returned a replaced prefix");
	testRequire(xrtNetBufPoolDestroy(pPool), "pullup retained a pool lease");
}



/* Move 必须转移块所有权而不复制，并保持源缓冲可继续使用。 */
static void testNetBufMove(void)
{
	xnetbuf Left;
	xnetbuf Right;
	xnetspan Before;
	xnetspan After;

	testRequire(xrtNetBufInit(&Left, NULL) && xrtNetBufInit(&Right, NULL),
		"move buffer init failed");
	testRequire(xrtNetBufAppend(&Left, "left", 4) &&
		xrtNetBufAppend(&Right, "right", 5),
		"move setup append failed");
	testRequire(xrtNetBufFront(&Right, &Before),
		"move source front query failed");
	testRequire(xrtNetBufMove(&Left, &Right),
		"buffer move failed");
	testRequire((xrtNetBufSize(&Left) == 9) && xrtNetBufEmpty(&Right),
		"buffer move sizes mismatch");
	testRequire(xrtNetBufSpans(&Left, &After, 1) == 1,
		"moved buffer span query failed");
	testRequire(xrtNetBufAppend(&Right, "new", 3),
		"moved-from buffer cannot be reused");
	(void)Before;
	(void)After;
	xrtNetBufClear(&Left);
	xrtNetBufClear(&Right);
}



/* 活动尾部预留期间可以消费已提交前缀，但其他结构修改仍必须被拒绝。 */
static void testNetBufConsumeReservedTail(void)
{
	xnetbuf Buffer;
	xnetwspan Write;
	xnetspan Read = { (cbytes)"dirty", 5 };
	char sOutput[8] = { 0 };

	testRequire(xrtNetBufInit(&Buffer, NULL),
		"reserved-tail buffer init failed");
	testRequire(xrtNetBufReserve(&Buffer, 6, &Write),
		"reserved-tail prefix reserve failed");
	memcpy(Write.Data, "old", 3);
	testRequire(xrtNetBufCommit(&Buffer, 3) &&
		xrtNetBufReserve(&Buffer, 3, &Write) && !Buffer.ReservedNew,
		"existing tail reservation failed");
	testRequire(Write.Size >= 3,
		"existing tail reservation is too small");
	testRequire(xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 3,
		"committed prefix read during reservation failed");
	testRequire((memcmp(sOutput, "old", 3) == 0) && xrtNetBufEmpty(&Buffer),
		"committed prefix changed during reservation");
	testRequire((xrtNetBufSpanCount(&Buffer) == 0) &&
		!xrtNetBufFront(&Buffer, &Read) &&
		(Read.Data == NULL) && (Read.Size == 0),
		"consumed reserved tail published an empty span");
	testRequire(!xrtNetBufAppend(&Buffer, "x", 1),
		"append unexpectedly changed a buffer with an active reservation");
	memcpy(Write.Data, "new", 3);
	testRequire(xrtNetBufCommit(&Buffer, 3),
		"existing tail reservation commit failed after prefix consumption");
	memset(sOutput, 0, sizeof(sOutput));
	testRequire(xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 3,
		"committed reservation read failed");
	testRequire(memcmp(sOutput, "new", 3) == 0,
		"committed reservation contents mismatch");
	xrtNetBufClear(&Buffer);
}



/* 独立新尾块在提交前不属于可读链，旧前缀可被完整消费后再接入新数据。 */
static void testNetBufConsumeBeforeNewTailCommit(void)
{
	xnetbuf Buffer;
	xnetwspan Write;
	char sPrefix[] = "prefix";
	char sOutput[8] = { 0 };

	testRequire(xrtNetBufInit(&Buffer, NULL),
		"new-tail buffer init failed");
	testRequire(xrtNetBufAppendBorrow(&Buffer, sPrefix, strlen(sPrefix)),
		"new-tail borrowed prefix append failed");
	testRequire(xrtNetBufReserve(&Buffer, 4, &Write),
		"new tail reservation failed");
	testRequire(Write.Size >= 4,
		"new tail reservation is too small");
	testRequire(xrtNetBufConsume(&Buffer, strlen(sPrefix)) == strlen(sPrefix),
		"borrowed prefix consume during new tail reservation failed");
	testRequire(xrtNetBufEmpty(&Buffer),
		"uncommitted new tail became readable");
	memcpy(Write.Data, "tail", 4);
	testRequire(xrtNetBufCommit(&Buffer, 4),
		"new tail commit failed after prefix consumption");
	testRequire(xrtNetBufRead(&Buffer, sOutput, sizeof(sOutput)) == 4,
		"newly linked tail read failed");
	testRequire(memcmp(sOutput, "tail", 4) == 0,
		"newly linked tail contents mismatch");
	xrtNetBufClear(&Buffer);
}



/* 文件区间计入逻辑长度和块租约，不应增加池的实时或峰值内存。 */
static void testNetBufFilePool(void)
{
	xnetbufpool* pPool = xrtNetBufPoolCreate(NULL);
	xnetbuf Data, File;
	xnetbufpoolinfo Info;
	size_t iReleased = 0;
	char Descriptor = 0;

	testRequire(pPool && xrtNetBufInit(&Data, pPool) && xrtNetBufInit(&File, pPool) &&
		xrtNetBufAppendBorrow(&Data, "x", 1) &&
		__xrtNetBufAppendFile(&File, &Descriptor, 4096, testNetBufRelease, &iReleased),
		"pooled file setup failed");
	xrtNetBufPoolGet(pPool, &Info);
	testRequire(Info.LiveBlocks == 2 && Info.RefCount == 2 && Info.LiveBytes == 1 &&
		Info.PeakBytes == 1 && xrtNetBufSize(&File) == 4096, "file inflated pool bytes");
	xrtNetBufClear(&File);
	testRequire(__xrtNetBufAppendFile(&File, &Descriptor, SIZE_MAX, testNetBufRelease, &iReleased) &&
		xrtNetBufConsume(&File, SIZE_MAX - 1) == SIZE_MAX - 1 && xrtNetBufSize(&File) == 1,
		"file length overflowed unrelated pool bytes");
	xrtNetBufClear(&File);
	xrtNetBufClear(&Data);
	xrtNetBufPoolGet(pPool, &Info);
	testRequire(iReleased == 2 && !Info.LiveBlocks && !Info.LiveBytes && Info.PeakBytes == 1 &&
		xrtNetBufPoolDestroy(pPool), "pooled file cleanup failed");
}



/* 文件区间只能由发送文件路径解释，所有字节 API 必须停在其边界。 */
static void testNetBufFileExtentBoundary(void)
{
	xnetbuf Buffer;
	xnetspan Span = { (cbytes)"dirty", 5 };
	char sOutput[8] = { 0 };
	char Descriptor = 0;
	ptr pDescriptor = NULL;
	size_t iOffset = 0;
	size_t iSize = 0;
	size_t iReleased = 0;

	testRequire(xrtNetBufInit(&Buffer, NULL) &&
		xrtNetBufAppendBorrow(&Buffer, "a", 1) &&
		xrtNetBufAppendBorrow(&Buffer, "b", 1) &&
		__xrtNetBufAppendFile(
			&Buffer,
			&Descriptor,
			4,
			testNetBufRelease,
			&iReleased
		) && xrtNetBufAppend(&Buffer, "cd", 2),
		"file extent buffer setup failed");
	testRequire((xrtNetBufPeek(
		&Buffer,
		0,
		sOutput,
		sizeof(sOutput)
	) == 2) && (memcmp(sOutput, "ab", 2) == 0),
		"buffer peek crossed a file extent");
	testRequire(xrtNetBufFind(&Buffer, 'c', 0) == XRT_NPOS &&
		xrtNetBufFind(&Buffer, 'c', 6) == XRT_NPOS &&
		xrtNetBufPeek(&Buffer, 6, sOutput, 2) == 0,
		"buffer byte offset skipped a file extent");
	xrtClearError();
	testRequire(!xrtNetBufPullup(&Buffer, 3, &Span) && !Span.Data && !Span.Size &&
		xrtErrorKind(xrtGetError()) == XERR_STATE && xrtNetBufSize(&Buffer) == 8 &&
		xrtNetBufSpanCount(&Buffer) == 4, "failed pullup changed the file boundary");
	xrtClearError();
	testRequire(xrtNetBufPullup(&Buffer, 2, &Span) && Span.Size == 2 &&
		!memcmp(Span.Data, "ab", 2), "pullup rejected the exact memory prefix");
	testRequire(xrtNetBufConsume(&Buffer, 2) == 2,
		"file extent prefix consume failed");
	testRequire(!xrtNetBufFront(&Buffer, &Span) &&
		(Span.Data == NULL) && (Span.Size == 0),
		"buffer front exposed a file descriptor as bytes");
	xrtClearError();
	testRequire(!xrtNetBufPullup(&Buffer, 1, &Span) &&
		(xrtErrorKind(xrtGetError()) == XERR_STATE),
		"buffer pullup accepted a file extent");
	xrtClearError();
	testRequire((xrtNetBufRead(
		&Buffer,
		sOutput,
		sizeof(sOutput)
	) == 0) && (xrtNetBufSize(&Buffer) == 6),
		"buffer read consumed a file extent");
	testRequire(__xrtNetBufFileFront(
		&Buffer,
		&pDescriptor,
		&iOffset,
		&iSize
	) && (pDescriptor == &Descriptor) &&
		(iOffset == 0) && (iSize == 4),
		"file extent accessor mismatch");
	testRequire(xrtNetBufConsume(&Buffer, 4) == 4 &&
		(iReleased == 1) && xrtNetBufFront(&Buffer, &Span) &&
		(Span.Size == 2) && (memcmp(Span.Data, "cd", 2) == 0),
		"buffer did not resume bytes after a file extent");
	xrtNetBufClear(&Buffer);
}



/* 执行网络缓冲链基础回归。 */
int main(void)
{
	testNetBufBasics();
	testNetBufSpans();
	testNetBufPrepend();
	testNetBufOwnership();
	testNetBufReleaseAppend();
	testNetBufReleasePrepend();
	testNetBufPullup();
	testNetBufPullupReentrant();
	testNetBufMove();
	testNetBufConsumeReservedTail();
	testNetBufConsumeBeforeNewTailCommit();
	testNetBufFilePool();
	testNetBufFileExtentBoundary();
	return 0;
}
