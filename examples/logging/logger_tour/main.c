/*
 * 范例：logging/logger_tour —— Logger 层管理：默认/引用/级别/命名
 * ----------------------------------------------------------------
 * 演示 API：
 *   xrtLogDefault / xrtLogSetDefault / xrtLogRef
 *   xrtLogName / xrtLogLevel / xrtLogSetLevel
 *   xrtLogSubmit / xrtLogConsole / xrtLogConsoleConfigInit
 * 核心模块单头编译
 *   gcc -O1 -DXRT_MODULE_LOGGER_CORE -DXRT_IMPLEMENTATION -I single \
 *       examples/logging/logger_tour/main.c
 * 只启用 LOGGER_CORE 时没有控制台，提交结果为 skipped。
 * 启用 LOGGER_CONSOLE 时的预期输出：
 *   default-logger=ok name=demo-tour level=0
 *   set-level=1 console-config=ok
 *   submit=1
 *   ref-release=ok
 */

#include <stdio.h>
#include <xrt.h>

#define SV(x) XRT_STR_LITERAL(x)

int main(void)
{
	xlogger* pLogger = xrtLogCreate(SV("demo-tour"), XLOG_TRACE);
	xlogger* pDefault;
	xlogger* pRef;
	xlogrecord Record = { 0 };
	xlogresult Expected = XLOG_RESULT_SKIPPED;
	bool Ok = false;

	/* 设置和读取默认 Logger 都会增加引用。 */
	if ( (pLogger == NULL) || !xrtLogSetDefault(pLogger) ) {
		xrtLogFree(pLogger);
		return 1;
	}
	pDefault = xrtLogDefault();
	if ( pDefault != pLogger ) goto done;
	printf("default-logger=ok name=%.*s level=%d\n",
		(int)xrtLogName(pDefault).Size, xrtLogName(pDefault).Data,
		(int)xrtLogLevel(pDefault));
	if ( !xrtLogSetLevel(pLogger, XLOG_WARN) ) goto done;
	printf("set-level=1");

#if defined(XRT_FEATURE_LOGGER_CONSOLE)
	{
		xlogconsoleconfig Config;
		xlogsink* pConsole;
		bool Attached;

		if ( !xrtLogConsoleConfigInit(&Config) ) goto done;
		pConsole = xrtLogConsole(&Config);
		if ( pConsole == NULL ) goto done;
		Attached = xrtLogAttach(pDefault, pConsole);
		xrtLogSinkFree(pConsole);
		if ( !Attached ) goto done;
		printf(" console-config=ok");
		Expected = XLOG_RESULT_WRITTEN;
	}
#endif
	printf("\n");

	/* 只启用核心模块时没有输出目标，提交结果为跳过。 */
	Record.Level = XLOG_ERROR;
	Record.Message = SV("direct submit");
	if ( xrtLogSubmit(pDefault, &Record) != Expected ) goto done;
	printf("submit=%s\n", Expected == XLOG_RESULT_WRITTEN ? "1" : "skipped");

	pRef = xrtLogRef(pLogger);
	Ok = pRef != NULL;
	printf("ref-release=%s\n", Ok ? "ok" : "fail");
	xrtLogFree(pRef);
done:
	xrtLogFree(pDefault);
	(void)xrtLogSetDefault(NULL);
	xrtLogFree(pLogger);
	return Ok ? 0 : 1;
}
