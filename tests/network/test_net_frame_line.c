#include "../test.h"
#include "../../src/internal/xrt_net_buffer.h"



/* 验证默认 LF framing 的增量搜索、payload 读取和消费。 */
static void testNetLineIncremental(void)
{
	xnetlineconfig Config;
	xnetlineframer Framer;
	xnetframe Frame;
	xnetbuf Buffer;
	char sOutput[8] = { 0 };

	xrtNetLineConfigInit(&Config);
	testRequire(xrtNetLineInit(&Framer, &Config),
		"line framer init failed");
	testRequire(xrtNetBufInit(&Buffer, NULL) &&
		xrtNetBufAppend(&Buffer, "hel", 3),
		"line incremental prefix setup failed");
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_MORE, "line prefix did not request more input");
	testRequire(xrtNetBufAppend(&Buffer, "lo\nrest", 7),
		"line incremental suffix append failed");
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_READY && (Frame.PayloadSize == 5) &&
		(Frame.FrameSize == 6) && (Frame.Declared == 5),
		"line incremental frame mismatch");
	testRequire(xrtNetFrameCopy(
			&Buffer, &Frame, sOutput, sizeof(sOutput)
		) == 5 && (memcmp(sOutput, "hello", 5) == 0),
		"line incremental payload mismatch");
	testRequire(xrtNetFrameConsume(&Buffer, &Frame) &&
		(xrtNetBufSize(&Buffer) == 4),
		"line incremental consume mismatch");
	xrtNetBufClear(&Buffer);
}



/* 验证大量单字节块逐次追加时游标始终从旧块尾继续。 */
static void testNetLineFragmentedIncremental(void)
{
	static const uint8 iByte = 'a';
	static const char sDelimiter[] = "\r\n";
	xnetlineconfig Config;
	xnetlineframer Framer;
	xnetframe Frame;
	xnetbuf Buffer;
	size_t i;

	xrtNetLineConfigInit(&Config);
	Config.Delimiter.Data = (cbytes)sDelimiter;
	Config.Delimiter.Size = sizeof(sDelimiter) - 1u;
	Config.MaxPayload = 4096;
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetBufInit(&Buffer, NULL),
		"line fragmented setup failed");
	for ( i = 0; i < Config.MaxPayload; i++ ) {
		testRequire(xrtNetBufAppendBorrow(&Buffer, &iByte, 1) &&
			xrtNetLineNext(&Framer, &Buffer, &Frame) ==
			XNET_FRAME_MORE && (Framer.Search == (i + 1u)) &&
			(Framer.Cursor == Buffer.Tail),
			"line fragmented cursor did not advance incrementally");
	}
	testRequire(xrtNetBufAppendBorrow(&Buffer, sDelimiter, 1) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE &&
		xrtNetBufAppendBorrow(&Buffer, sDelimiter + 1, 1) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_READY &&
		(Frame.PayloadSize == Config.MaxPayload),
		"line fragmented delimiter mismatch");
	xrtNetBufClear(&Buffer);
}



/* 验证任意长度借用分隔符、跨块匹配、自重叠和包含分隔符。 */
static void testNetLineDelimiter(void)
{
	static const char sLongDelimiter[] = "--delimiter-over-16--";
	xnetlineconfig Config;
	xnetlineframer Framer;
	xnetframe Frame;
	xnetbuf Buffer;

	testRequire(xrtNetBufInit(&Buffer, NULL),
		"line delimiter buffer init failed");
	xrtNetLineConfigInit(&Config);
	Config.Delimiter.Data = (cbytes)"\r\n";
	Config.Delimiter.Size = 2;
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetBufAppendBorrow(&Buffer, "alpha\r", 6) &&
		xrtNetBufAppendBorrow(&Buffer, "\nbeta", 5),
		"line cross-block setup failed");
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_READY && (Frame.PayloadSize == 5) &&
		(Frame.FrameSize == 7),
		"line cross-block delimiter mismatch");
	xrtNetBufClear(&Buffer);

	Config.Delimiter.Data = (cbytes)"abab";
	Config.Delimiter.Size = 4;
	Config.IncludeDelimiter = true;
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetBufAppend(&Buffer, "aabab-tail", 10),
		"line overlap delimiter setup failed");
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_READY && (Frame.PayloadSize == 5) &&
		(Frame.FrameSize == 5) && (Frame.Declared == 1),
		"line overlapping delimiter mismatch");
	xrtNetBufClear(&Buffer);

	/* 尾块内补入的字节使旧候选失配，新候选随后跨两个追加块完成。 */
	xnetwspan Write;
	testRequire(xrtNetBufReserve(&Buffer, 4, &Write), "line pending tail reserve failed");
	memcpy(Write.Data, "aba", 3);
	testRequire(xrtNetBufCommit(&Buffer, 3) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE &&
		xrtNetBufAppend(&Buffer, "a", 1) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE &&
		xrtNetBufAppendBorrow(&Buffer, "b", 1) && xrtNetBufAppendBorrow(&Buffer, "ab", 2) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_READY &&
		Frame.Declared == 3 && Frame.FrameSize == 7 && Frame.PayloadSize == 7,
		"line pending delimiter lost an overlapping candidate");
	xrtNetBufClear(&Buffer);

	Config.Delimiter.Data = (cbytes)sLongDelimiter;
	Config.Delimiter.Size = sizeof(sLongDelimiter) - 1u;
	Config.IncludeDelimiter = false;
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetBufAppend(&Buffer, "x", 1) &&
		xrtNetBufAppendBorrow(
			&Buffer, sLongDelimiter, sizeof(sLongDelimiter) - 1u
		), "line long delimiter setup failed");
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_READY && (Frame.PayloadSize == 1),
		"line framer retained a fixed delimiter cap");
	xrtNetBufClear(&Buffer);
}



/* 验证 payload 上限在分隔符位置而非总缓冲末端执行。 */
static void testNetLineLimit(void)
{
	xnetlineconfig Config;
	xnetlineframer Framer;
	xnetframe Frame;
	xnetbuf Buffer;

	xrtNetLineConfigInit(&Config);
	Config.MaxPayload = 3;
	Config.Delimiter.Data = (cbytes)"\r\n";
	Config.Delimiter.Size = 2;
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetBufInit(&Buffer, NULL) &&
		xrtNetBufAppend(&Buffer, "abc\r", 4),
		"line limit partial setup failed");
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_MORE, "line limit rejected a partial legal delimiter");
	testRequire(xrtNetBufAppend(&Buffer, "\n", 1) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_READY,
		"line limit rejected delimiter at exact payload limit");
	xrtNetBufClear(&Buffer);
	testRequire(xrtNetLineReset(&Framer) &&
		xrtNetBufAppend(&Buffer, "abcd\r\n", 6),
		"line over-limit setup failed");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_ERROR &&
		(xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_LIMIT),
		"line framer accepted a delimiter after the payload limit");
	xrtNetBufClear(&Buffer);

	Config.Delimiter = (xbytesview){ (cbytes)"\r\n--", 4 };
	testRequire(xrtNetLineInit(&Framer, &Config) && xrtNetBufAppend(&Buffer, "abc\r", 4) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE &&
		xrtNetBufAppendBorrow(&Buffer, "X", 1), "line partial limit setup failed");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_ERROR &&
		xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_LIMIT && !Frame.FrameSize &&
		!Framer.Input && !Framer.Cursor && xrtNetBufSize(&Buffer) == 5,
		"line framer waited for an impossible delimiter past the limit");
	xrtNetBufClear(&Buffer);

	Config.MaxPayload = 0;
	testRequire(xrtNetLineInit(&Framer, &Config) && xrtNetBufAppendBorrow(&Buffer, "\r\n", 2) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE &&
		xrtNetBufAppendBorrow(&Buffer, "--x", 3) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_READY &&
		!Frame.PayloadSize && Frame.FrameSize == 4 && xrtNetFrameConsume(&Buffer, &Frame),
		"zero payload limit rejected an empty line");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_ERROR &&
		xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_LIMIT,
		"zero payload limit accepted a nonempty line");
	xrtNetBufClear(&Buffer);
}



/* 记录文件区间的实际释放次数。 */
static void testLineFileRelease(ptr pContext, cbytes pData, size_t iSize)
{
	testRequire(pData && iSize == 1, "line file release mismatch");
	(*(int*)pContext)++;
}



/* 描述符字节不能单独构成分隔符，也不能补全前一个内存块的分隔符。 */
static void testNetLineFile(void)
{
	xnetlineconfig Config;
	xnetlineframer Framer;
	xnetframe Frame;
	xnetbuf Buffer;
	char Descriptor = '\n';
	int Released = 0;

	xrtNetLineConfigInit(&Config);
	Config.Delimiter = (xbytesview){ (cbytes)"\r\n", 2 };
	testRequire(xrtNetLineInit(&Framer, &Config) && xrtNetBufInit(&Buffer, NULL) &&
		xrtNetBufAppendBorrow(&Buffer, "ok\r\n\r", 5) &&
		__xrtNetBufAppendFile(&Buffer, &Descriptor, 1, testLineFileRelease, &Released) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_READY &&
		Frame.FrameSize == 4 && xrtNetFrameConsume(&Buffer, &Frame),
		"line framer lost a complete frame before a file");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_ERROR &&
		xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_STATE && !Frame.FrameSize &&
		xrtNetBufSize(&Buffer) == 2 && xrtNetBufConsume(&Buffer, 1) == 1,
		"line delimiter crossed into a file");
	xrtNetLineConfigInit(&Config);
	xrtClearError();
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_ERROR &&
		xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_STATE && !Frame.FrameSize &&
		!Released && xrtNetBufSize(&Buffer) == 1, "line exposed file descriptor bytes");
	xrtNetBufClear(&Buffer);
	testRequire(Released == 1, "line file release count mismatch");
}



/* 验证配置和状态失败不产生未定义帧。 */
static void testNetLineInvalid(void)
{
	xnetlineconfig Config;
	xnetlineframer Framer;
	xnetframe Frame;
	xnetbuf Buffer;
	xnetbuf Other;

	memset(&Framer, 0, sizeof(Framer));
	testRequire(xrtNetBufInit(&Buffer, NULL),
		"line invalid buffer init failed");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_ERROR &&
		(xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_STATE),
		"line framer accepted invalid state");
	xrtNetLineConfigInit(&Config);
	Config.Delimiter.Data = NULL;
	Config.Delimiter.Size = 1;
	xrtClearError();
	testRequire(!xrtNetLineInit(&Framer, &Config) &&
		(xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_CONFIG),
		"line framer accepted invalid delimiter storage");
	Config.Delimiter.Size = 0;
	xrtClearError();
	testRequire(!xrtNetLineInit(&Framer, &Config) &&
		(xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_CONFIG),
		"line framer accepted an empty delimiter");
	xrtNetLineConfigInit(&Config);
	testRequire(xrtNetLineInit(&Framer, &Config) &&
		xrtNetBufInit(&Other, NULL) &&
		xrtNetBufAppend(&Buffer, "a", 1) &&
		xrtNetBufAppend(&Other, "b", 1) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE,
		"line state contract setup failed");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Other, &Frame) ==
		XNET_FRAME_ERROR &&
		(xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_STATE),
		"line framer accepted another input before reset");
	testRequire(xrtNetLineReset(&Framer) &&
		xrtNetLineNext(&Framer, &Buffer, &Frame) == XNET_FRAME_MORE &&
		(xrtNetBufConsume(&Buffer, 1) == 1),
		"line shrink contract setup failed");
	xrtClearError();
	testRequire(xrtNetLineNext(&Framer, &Buffer, &Frame) ==
		XNET_FRAME_ERROR &&
		(xrtErrorCode(xrtGetError()) == XNET_ERROR_FRAME_STATE),
		"line framer accepted a consumed prefix before reset");
	xrtNetBufClear(&Other);
	xrtNetBufClear(&Buffer);
}



/* 执行行 framing 的增量、分隔符、上限和非法状态测试。 */
int main(void)
{
	testNetLineIncremental();
	testNetLineFragmentedIncremental();
	testNetLineDelimiter();
	testNetLineLimit();
	testNetLineFile();
	testNetLineInvalid();
	return 0;
}
