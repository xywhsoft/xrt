/*
 * 范例：logging/sink_tour —— Sink 管理族 + 字段构造全接口
 * ----------------------------------------------------------------
 * 演示 API：
 *   【Sink 管理】  xrtLogConsoleConfigInit / xrtLogConsole（自定义控制台）
 *                  xrtLogSinkRef / xrtLogSinkName / xrtLogSinkLevel /
 *                  xrtLogSinkSetLevel / xrtLogSinkCount / xrtLogSinkStats
 *                  xrtLogDetach / xrtLogDetachAll
 *   【字段构造】  xrtLogFieldNull / Float / String / Time / Error
 *   【格式化】    xrtLogTextWrite / xrtLogFieldsPrintf / xrtLogFieldsPrintfV /
 *                  xrtLogSourcePrintf / xrtLogSourcePrintfV
 *   【校验】      xrtLogTextConfigValidate / xrtLogJsonConfigValidate /
 *                  xrtLogRecordValidate
 *   【配置器】    xrtLogTextFile / xrtLogJsonFile（带路径回调）
 *                  xrtLogFilePath / xrtLogFileReopen / xrtLogFileRotate /
 *                  xrtLogFileStats
 * 核心模块单头编译
 *   gcc -O1 -DXRT_MODULE_LOGGER_CORE -DXRT_IMPLEMENTATION -I single \
 *       examples/logging/sink_tour/main.c
 * 仅启用 LOGGER_CORE 时使用计数 Sink，跳过可选模块。
 * 完整构建的预期输出（printf 行如下；控制台 Sink 的日志行含
 *   时间戳并与 printf 交错，此处不列）：
 *   sink: name=console count=1 level=3 stats-ok
 *   fields: null+float+string+time+error = 5
 *   text-write: TRACE -
 *   ok(9)
 *   validate: text=1 json=1 record=1
 *   file-path=临时文件路径（同时启用 FILE_TEMP 和两种文件 Sink）
 *   log-stats=1
 *   detach-single=1 detach-all=0
 *
 * 文件专用族（FilePath/Reopen/Rotate/Stats）面向运行时运维：
 *   Rotate 触发立即轮转、Reopen 支持日志被外部截断后重开。
 */

#include <stdio.h>
#include <stdarg.h>
#include <xrt.h>

#define SV(x) XRT_STR_LITERAL(x)

#if !defined(XRT_FEATURE_LOGGER_CONSOLE)
/* 无控制台模块时只统计记录，由 Sink 核心维护写入计数。 */
static xlogresult countRecord(const xlogrecord* pRecord, ptr pUserData)
{
	(void)pRecord;
	(void)pUserData;
	return XLOG_RESULT_WRITTEN;
}
#endif

#if defined(XRT_FEATURE_LOGGER_FORMAT_TEXT)
/* TextWrite 输出回调（与 json 范例同型）。 */
static bool writeSink(xbytesview Data, ptr pUserData)
{
	FILE* pFile = (FILE*)pUserData;

	return fwrite(Data.Data, 1u, Data.Size, pFile) == Data.Size;
}
#endif

#if defined(XRT_FEATURE_LOGGER_PRINTF)
/* 包装 PrintfV（va_list 版）。 */
static xlogresult logFieldsV(xlogger* pLogger, cstr sFmt, ...)
{
	va_list Args;
	xlogresult Result;

	va_start(Args, sFmt);
	Result = xrtLogFieldsPrintfV(pLogger, XLOG_INFO, NULL, 0u, sFmt, Args);
	va_end(Args);
	return Result;
}

/* 包装 PrintfV（最底层 va_list printf）。 */
static xlogresult logPrintfV(xlogger* pLogger, cstr sFmt, ...)
{
	va_list Args;
	xlogresult Result;

	va_start(Args, sFmt);
	Result = xrtLogPrintfV(pLogger, XLOG_INFO, sFmt, Args);
	va_end(Args);
	return Result;
}

/* 包装 SourcePrintfV（带来源的 va_list 版）。 */
static xlogresult logSourceV(xlogger* pLogger, xloglevel Level, cstr sFmt, ...)
{
	va_list Args;
	xlogresult Result;

	va_start(Args, sFmt);
	Result = xrtLogSourcePrintfV(pLogger, Level, NULL, 0u, SV("demo.c"), SV("main"), 1u, 0u, sFmt, Args);
	va_end(Args);
	return Result;
}
#endif

#if defined(XRT_FEATURE_FILE_TEMP) && defined(XRT_FEATURE_LOGGER_FILE_TEXT) && \
	defined(XRT_FEATURE_LOGGER_FILE_JSON)
#define XRT_EXAMPLE_FILE_SINKS
/* 仅轮转和清理本次独占创建的临时文件。 */
static void fileSinks(void)
{
	xlogfileoptions Options;
	xlogfilestats Stats;
	str sPath = NULL;
	xfile File = xrtFileTemp(NULL, "xrt-sink-tour-", ".log", &sPath);

	if ( File == NULL ) return;
	if ( xrtClose(File) && xrtLogFileOptionsInit(&Options, sPath) ) {
		xlogsink* pFile;

		Options.BackupCount = 0u;
		pFile = xrtLogTextFile(&Options, NULL);
		if ( pFile != NULL ) {
			cstr sName = xrtLogFilePath(pFile);

			printf("file-path=%s\n", sName ? sName : "?");
			(void)xrtLogFileRotate(pFile);
			(void)xrtLogFileReopen(pFile);
			(void)xrtLogFileStats(pFile, &Stats);
			xrtLogSinkFree(pFile);
		}
		xrtLogSinkFree(xrtLogJsonFile(&Options, NULL));
	}
	(void)xrtFileDelete(sPath);
	xrtFree(sPath);
}
#endif

int main(void)
{
	xlogsink* pSink;
	xlogger* pLogger;
	xlogstats Stats;

#if defined(XRT_FEATURE_LOGGER_CONSOLE)
	xlogconsoleconfig Config;

	if ( !xrtLogConsoleConfigInit(&Config) ) return 1;
	pSink = xrtLogConsole(&Config);
#else
	xlogsinkconfig Config = { 0 };

	Config.Name = SV("count");
	Config.Write = countRecord;
	pSink = xrtLogSinkCreate(&Config);
#endif
	if ( pSink == NULL ) return 1;
	pLogger = xrtLogCreate(SV("sink-tour"), XLOG_TRACE);
	if ( (pLogger == NULL) || !xrtLogAttach(pLogger, pSink) ) {
		xrtLogSinkFree(pSink);
		xrtLogFree(pLogger);
		return 2;
	}

	/* Sink 管理族：Name / Level / SetLevel / Count / Stats。 */
	printf("sink: name=%.*s",
		(int)xrtLogSinkName(pSink).Size, xrtLogSinkName(pSink).Data);
	printf(" count=%zu", xrtLogSinkCount(pLogger));
	(void)xrtLogSinkSetLevel(pSink, XLOG_WARN);
	printf(" level=%d", (int)xrtLogSinkLevel(pSink));
	xlogsink* pRef = xrtLogSinkRef(pSink);
	if ( pRef && xrtLogSinkStats(pRef, &Stats) ) {
		printf(" stats-ok");
	}
	xrtLogSinkFree(pRef);
	printf("\n");

	/* 字段构造族五种（Null/Float/String/Time/Error）。 */
	{
		xlogfield Fields[5];
		size_t i = 0;

		Fields[i++] = xrtLogFieldNull(SV("n"));
		Fields[i++] = xrtLogFieldFloat(SV("f"), 1.5);
		Fields[i++] = xrtLogFieldString(SV("s"), SV("val"));
		Fields[i++] = xrtLogFieldTime(SV("t"), xrtNow());
		Fields[i++] = xrtLogFieldError(SV("e"), NULL);
		printf("fields: null+float+string+time+error = %zu\n", i);
		(void)xrtLogFields(pLogger, XLOG_ERROR, SV("fields demo"), Fields, i);
#if defined(XRT_FEATURE_LOGGER_PRINTF)
		(void)xrtLogFieldsPrintf(pLogger, XLOG_ERROR, Fields, i, "count=%d", (int)i);
#endif
	}

#if defined(XRT_FEATURE_LOGGER_PRINTF)
	(void)xrtLogSourcePrintf(pLogger, XLOG_WARN, NULL, 0u,
		SV("demo.c"), SV("main"), 1u, 0u, "src=%s", "printf");
	(void)logSourceV(pLogger, XLOG_WARN, "srcv=%d", 42);
	(void)xrtLogPrintf(pLogger, XLOG_INFO, "plain=%d", 1);
	(void)logFieldsV(pLogger, "fsv=%s", "v");
	(void)logPrintfV(pLogger, "pv=%d", 7);
#endif

#if defined(XRT_FEATURE_LOGGER_FORMAT_TEXT)
	/* 文本输出和配置校验。 */
	{
		size_t iSize = 0;
		xlogtextconfig TextConfig;

		(void)xrtLogTextConfigInit(&TextConfig, XLOG_TEXT_SIMPLE);
		printf("text-write: ");
		if ( xrtLogTextWrite(&(xlogrecord){ 0 }, &TextConfig,
			writeSink, stdout, &iSize) ) {
			printf("ok(%zu)", iSize);
		}
		printf("\n");
		printf("validate: text=%d",
			xrtLogTextConfigValidate(&TextConfig) ? 1 : 0);
	}
#else
	printf("validate:");
#endif
#if defined(XRT_FEATURE_LOGGER_FORMAT_JSON)
	{
		xlogjsonconfig JsonConfig;

		(void)xrtLogJsonConfigInit(&JsonConfig);
		printf(" json=%d",
			xrtLogJsonConfigValidate(&JsonConfig) ? 1 : 0);
	}
#endif
	printf(" record=%d\n", xrtLogRecordValidate(&(xlogrecord){ 0 }) ? 1 : 0);

#if defined(XRT_EXAMPLE_FILE_SINKS)
	fileSinks();
#endif

	/* LogStats：Logger 级统计快照（区别于 Sink 级 Stats）。 */
	{
		xlogstats LogStats;

		printf("log-stats=%d\n", xrtLogStats(pLogger, &LogStats) ? 1 : 0);
	}

	/* Source：非 printf 版直接提交（消息为字符串视图）。 */
	(void)xrtLogSource(pLogger, XLOG_WARN, SV("direct source"), NULL, 0u,
		SV("demo.c"), SV("main"), 1u, 0u);

	/* Detach（单个）/ DetachAll（剩余全部）/ SinkRef 收尾。 */
	printf("detach-single=%d", xrtLogDetach(pLogger, pSink) ? 1 : 0);
	printf(" detach-all=%zu\n", xrtLogDetachAll(pLogger));
	xrtLogSinkFree(pSink);
	xrtLogFree(pLogger);
	return 0;
}
