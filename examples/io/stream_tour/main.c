/*
 * 范例：io/stream_tour —— Reader/Writer 全接口（内存/文件/缓冲/自定义）
 * ----------------------------------------------------------------
 * 演示 API：
 *   【Reader 读】  xrtReaderRead（部分读）/ ReadAll（读到新 Buffer）/
 *                  EOF / CanSeek / CanSize / Seek / Tell / Size /
 *                  CopyN（精确复制）/ CopyLimit（硬上限复制）
 *   【Reader 构建】 xrtReaderCreate（自定义回调表）/
 *                  FromBuffer / TakeBuffer / FromFile / TakeFile
 *   【LineReader】  xrtLineReaderCreate（非接管形态）
 *   【Writer 写】  xrtWriterWrite（部分写）/ WriteBuffer /
 *                  CanSeek / CanSize / Seek / Tell / Size / Flush
 *   【Writer 构建】 xrtWriterCreate（自定义回调表）/ Discard（丢弃计数）/
 *                  FromFile / TakeFile / OpenAppend
 * 只选 XRT_MODULE_IO 可运行内存与自定义回调部分。
 * XRT_MODULE_IO_BUFFER 启用缓冲演示，同时启用 XRT_MODULE_IO_FILE
 * 与 XRT_MODULE_IO_LINE 可演示文件追加和逐行读取。
 * 完整组合预期输出
 *   io: read=4 seek-tell=6 eof=0 readall=10
 *   io: copy-n=5 copy-limit=4
 *   io: custom reader/writer bytes=9 buffer take/discard/writebuffer ok file append lines=2
 *   io: custom close=1
 *
 * Reader/Writer 是统一抽象：内存/文件/缓冲/丢弃/自定义回调
 *   共享同一套定位与复制语义；Take 系列原子接管来源槽。
 */

#include <stdio.h>
#include <string.h>
#include <xrt.h>

/* 自定义 Reader 上下文：借用一段内存。 */
typedef struct examplemem {
	cbytes Data;
	size_t Size;
	size_t Pos;
	int Closes;
} examplemem;

static bool exampleRead(ptr pContext, ptr pBuffer, size_t iRequest,
	size_t* pRead)
{
	examplemem* pMem = (examplemem*)pContext;
	size_t iLeft = pMem->Size - pMem->Pos;
	size_t iGive = iRequest < iLeft ? iRequest : iLeft;

	memcpy(pBuffer, pMem->Data + pMem->Pos, iGive);
	pMem->Pos = pMem->Pos + iGive;
	*pRead = iGive;
	return true;
}

static bool exampleSeekMem(ptr pContext, int64 iOffset,
	xseek Origin, uint64* pPosition)
{
	examplemem* pMem = (examplemem*)pContext;
	uint64 uBase = Origin == XSEEK_START ? 0u :
		(Origin == XSEEK_END ? pMem->Size : pMem->Pos);
	uint64 uTarget = uBase + (uint64)iOffset;

	if ( uTarget > pMem->Size ) {
		return false;
	}
	pMem->Pos = (size_t)uTarget;
	*pPosition = uTarget;
	return true;
}

static bool exampleTellMem(ptr pContext, uint64* pPosition)
{
	*pPosition = ((examplemem*)pContext)->Pos;
	return true;
}

static bool exampleSizeMem(ptr pContext, uint64* pSize)
{
	*pSize = ((examplemem*)pContext)->Size;
	return true;
}

static bool exampleCloseMem(ptr pContext)
{
	((examplemem*)pContext)->Closes++;
	return true;
}

/* 自定义 Writer 上下文：累计字节数。 */
typedef struct examplesink {
	uint64 Written;
	int Flushes;
	int Closes;
} examplesink;

static bool exampleWrite(ptr pContext, const void* pData,
	size_t iSize, size_t* pWritten)
{
	examplesink* pSink = (examplesink*)pContext;

	(void)pData;
	pSink->Written = pSink->Written + iSize;
	*pWritten = iSize;
	return true;
}

static bool exampleFlushSink(ptr pContext)
{
	((examplesink*)pContext)->Flushes++;
	return true;
}

static bool exampleCloseSink(ptr pContext)
{
	((examplesink*)pContext)->Closes++;
	return true;
}

#if defined(XRT_FEATURE_IO_BUFFER)
/* 分别验证接管和借用，先释放 Reader 再释放所借用的缓冲。 */
static bool exampleBuffer(xwriter* pWriter, char* pOut)
{
	xbuffer* pBuffer = xrtBufferFrom(XRT_BYTES_LITERAL("buffer!"));
	xreader* pReader = NULL;
	xwriter* pDiscard = NULL;
	uint64 iCount;
	size_t iRead;
	bool bOk = false;

	if ( !pBuffer ) return false;
	pReader = xrtReaderTakeBuffer(&pBuffer);
	pDiscard = xrtWriterDiscard();
	if ( !pReader || pBuffer || !pDiscard ||
		 !xrtReaderCopy(pReader, pDiscard, &iCount) || iCount != 7u ||
		 !xrtWriterSize(pDiscard, &iCount) || iCount != 7u ) goto Cleanup;
	xrtReaderDestroy(pReader);
	pReader = NULL;

	pBuffer = xrtBufferFrom(XRT_BYTES_LITERAL("AB"));
	if ( !pBuffer ) goto Cleanup;
	pReader = xrtReaderFromBuffer(pBuffer);
	bOk = pReader && xrtReaderRead(pReader, pOut, 2u, &iRead) &&
		iRead == 2 && !memcmp(pOut, "AB", 2) &&
		xrtWriterSeek(pWriter, 0, XSEEK_START, NULL) &&
		xrtWriterWriteBuffer(pWriter, pBuffer) &&
		xrtWriterTell(pWriter, &iCount) && iCount == 2;

Cleanup:
	xrtReaderDestroy(pReader);
	xrtWriterDestroy(pDiscard);
	xrtBufferDestroy(pBuffer);
	return bOk;
}
#endif



#if defined(XRT_FEATURE_IO_FILE) && defined(XRT_FEATURE_IO_LINE)
/* 只清理本次排他创建的文件，逐行核对原文及追加内容。 */
static bool exampleFile(void)
{
	static const char sPath[] = "xrt-io-tour.tmp";
	xfile File = xrtOpen(sPath, XFILE_READ | XFILE_WRITE | XFILE_CREATE | XFILE_EXCLUSIVE);
	xreader* pReader = NULL;
	xwriter* pWriter = NULL;
	xlinereader* pLines = NULL;
	xlineview Line;
	uint64 iSize;
	size_t iWritten;
	bool bOk = false;

	if ( !File ) return false;
	pWriter = xrtWriterFromFile(File);
	pReader = xrtReaderFromFile(File);
	if ( !pReader || !xrtReaderCanSize(pReader) || !pWriter ||
		 !xrtWriterCanSize(pWriter) || !xrtWriterFlush(pWriter) ) goto Cleanup;
	xrtReaderDestroy(pReader);
	xrtWriterDestroy(pWriter);

	pReader = NULL;
	pWriter = xrtWriterTakeFile(&File);
	if ( !pWriter || File || !xrtWriterWriteFull(pWriter, "ab\n", 3, NULL) ||
		 !xrtWriterFlush(pWriter) ) goto Cleanup;
	xrtWriterDestroy(pWriter);

	pWriter = xrtWriterOpenAppend(sPath);
	if ( !pWriter || !xrtWriterWrite(pWriter, "cd\n", 3, &iWritten) ||
		 iWritten != 3 || !xrtWriterCanSeek(pWriter) ||
		 !xrtWriterSize(pWriter, &iSize) || iSize != 6 ||
		 !xrtWriterFlush(pWriter) ) goto Cleanup;
	xrtWriterDestroy(pWriter);
	pWriter = NULL;

	File = xrtOpen(sPath, XFILE_READ);
	if ( !File ) goto Cleanup;
	pReader = xrtReaderTakeFile(&File);
	if ( !pReader || File ) goto Cleanup;
	pLines = xrtLineReaderCreate(pReader, 64u);
	if ( !pLines ) goto Cleanup;
	for ( int i = 0; i < 2; ++i ) {
		if ( xrtLineReaderNext(pLines, &Line) != XLINE_NEXT_LINE ||
			 Line.Text.Size != 2 || memcmp(Line.Text.Data, i ? "cd" : "ab", 2) ) goto Cleanup;
	}
	bOk = xrtLineReaderNext(pLines, &Line) == XLINE_NEXT_END;

Cleanup:
	xrtLineReaderDestroy(pLines);
	xrtReaderDestroy(pReader);
	xrtWriterDestroy(pWriter);
	if ( File ) xrtClose(File);
	return xrtFileDelete(sPath) && bOk;
}
#endif



int main(void)
{
	static const char sText[] = "0123456789";
	xreader* pReader = NULL;
	xreader* pCustom = NULL;
	xwriter* pWriter = NULL;
	xwriter* pSink = NULL;
	examplemem Mem;
	examplesink Sink;
	xreaderops ReaderOps;
	xwriterops WriterOps;
	char Out[16];
	uint64 uPos = 0;
	uint64 uSize = 0;
	uint64 uCopied = 0;
	size_t iRead = 0;
	int iResult = 1;

	/* ---- 内存 Reader：读/定位/EOF/ReadAll ---- */
	pReader = xrtReaderFromMemory((xbytesview) {
		(cbytes)sText, sizeof(sText) - 1u
	});
	if ( (pReader == NULL) ||
		!xrtReaderCanSeek(pReader) ||
		!xrtReaderCanSize(pReader) ||
		!xrtReaderSize(pReader, &uSize) ||
		(uSize != 10u) ||
		!xrtReaderRead(pReader, Out, 4u, &iRead) ||
		(iRead != 4u) || (memcmp(Out, "0123", 4u) != 0) ||
		!xrtReaderTell(pReader, &uPos) || (uPos != 4u) ) {
		goto Cleanup;
	}
	/* Seek 回 2 后再读 4 字节 → "2345"，Tell=6。 */
	if ( !xrtReaderSeek(pReader, 2, XSEEK_START, &uPos) ||
		!xrtReaderRead(pReader, Out, 4u, &iRead) ||
		(memcmp(Out, "2345", 4u) != 0) ||
		!xrtReaderTell(pReader, &uPos) || (uPos != 6u) ||
		xrtReaderEOF(pReader) ) {
		goto Cleanup;
	}
	printf("io: read=4 seek-tell=%llu eof=0", (unsigned long long)uPos);
#if defined(XRT_FEATURE_IO_BUFFER)
	/* ReadAll：从头读全部到新 Buffer。 */
	xbuffer* pReadAll;
	if ( !xrtReaderSeek(pReader, 0, XSEEK_START, &uPos) ) {
		goto Cleanup;
	}
	pReadAll = xrtReaderReadAll(pReader, 64u);
	if ( !pReadAll ) goto Cleanup;
	bool bMatch = pReadAll->Size == 10u && !memcmp(pReadAll->Data, sText, 10u);
	printf(" readall=%zu\n", pReadAll->Size);
	xrtBufferDestroy(pReadAll);
	if ( !bMatch ) goto Cleanup;
	/* 成功 Seek 会清除 EOF，直接复用同一个 Reader。 */
	if ( !xrtReaderEOF(pReader) ||
		!xrtReaderSeek(pReader, 0, XSEEK_START, &uPos) ||
		xrtReaderEOF(pReader) ) {
		goto Cleanup;
	}

#else
	puts("");
	if ( !xrtReaderSeek(pReader, 0, XSEEK_START, NULL) ) goto Cleanup;
#endif

	/* ---- 复制族：精确 N 与硬上限；成功也核对计数出参。 ---- */
	pWriter = xrtWriterFromMemory(Out, sizeof(Out));
	if ( (pWriter == NULL) ||
		!xrtReaderCopyN(pReader, pWriter, 5u, &uCopied) ||
		(uCopied != 5u) || (memcmp(Out, sText, 5u) != 0) ||
		!xrtReaderSeek(pReader, 0, XSEEK_START, &uPos) ||
		!xrtWriterSeek(pWriter, 0, XSEEK_START, &uPos) ||
		!xrtReaderCopyLimit(pReader, pWriter, 64u, &uCopied) ||
		(uCopied != 10u) || (memcmp(Out, sText, 10u) != 0) ) {
		goto Cleanup;
	}
	/* 超限是错误而非成功截断；出参记录已经复制的 4 字节。 */
	if ( !xrtReaderSeek(pReader, 0, XSEEK_START, &uPos) ||
		xrtReaderEOF(pReader) ||
		!xrtWriterSeek(pWriter, 0, XSEEK_START, &uPos) ||
		xrtReaderCopyLimit(pReader, pWriter, 4u, &uCopied) ||
		(uCopied != 4u) ) {
		goto Cleanup;
	}
	xrtClearError();
	printf("io: copy-n=5 copy-limit=%llu\n",
		(unsigned long long)uCopied);

	/* ---- 自定义回调表 Reader + Writer ---- */
	memset(&Mem, 0, sizeof(Mem));
	Mem.Data = (cbytes)sText;
	Mem.Size = 9u;
	memset(&Sink, 0, sizeof(Sink));
	memset(&ReaderOps, 0, sizeof(ReaderOps));
	ReaderOps.Read = exampleRead;
	ReaderOps.Seek = exampleSeekMem;
	ReaderOps.Tell = exampleTellMem;
	ReaderOps.Size = exampleSizeMem;
	ReaderOps.Close = exampleCloseMem;
	memset(&WriterOps, 0, sizeof(WriterOps));
	WriterOps.Write = exampleWrite;
	WriterOps.Flush = exampleFlushSink;
	/* Writer 上下文是 examplesink，不能复用 examplemem 的 Close 回调。 */
	WriterOps.Close = exampleCloseSink;
	pCustom = xrtReaderCreate(&ReaderOps, &Mem);
	pSink = xrtWriterCreate(&WriterOps, &Sink);
	if ( (pCustom == NULL) || (pSink == NULL) ||
		!xrtReaderCopy(pCustom, pSink, &uCopied) ||
		(uCopied != 9u) || (Sink.Written != 9u) ||
		!xrtWriterFlush(pSink) || (Sink.Flushes != 1) ) {
		goto Cleanup;
	}
	printf("io: custom reader/writer bytes=%llu",
		(unsigned long long)uCopied);

#if defined(XRT_FEATURE_IO_BUFFER)
	if ( !exampleBuffer(pWriter, Out) ) goto Cleanup;
	printf(" buffer take/discard/writebuffer ok");
#endif
#if defined(XRT_FEATURE_IO_FILE) && defined(XRT_FEATURE_IO_LINE)
	if ( !exampleFile() ) goto Cleanup;
	printf(" file append lines=2");
#endif
	puts("");
	/* 自定义 Reader 的 Close 回调在销毁时触发一次。 */
	(void)xrtReaderDestroy(pCustom);
	pCustom = NULL;
	(void)xrtWriterDestroy(pSink);
	pSink = NULL;
	if ( (Mem.Closes != 1) || (Sink.Closes != 1) ) {
		goto Cleanup;
	}
	printf("io: custom close=%d\n", Mem.Closes);
	iResult = 0;

Cleanup:
	xrtReaderDestroy(pCustom);
	xrtReaderDestroy(pReader);
	xrtWriterDestroy(pSink);
	xrtWriterDestroy(pWriter);
	return iResult;
}
