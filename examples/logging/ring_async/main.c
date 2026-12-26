/*
 * 范例：logging/ring_async —— 向 Ring 和可选的 Async 包装器提交记录。
 * 模块宏：XRT_MODULE_LOGGER_RING，可同时启用 XRT_MODULE_LOGGER_ASYNC。
 * 不需要保留包装器引用时可以直接用 xrtLogAddRing 或 xrtLogAddAsync。
 * 这里用 xrtLogAttach，以便在刷新后从实际接收记录的包装器读取统计和错误。
 */

#include <stdio.h>
#include <xrt.h>



/* 两种包装器共用同一个同步输出目标。 */
static xlogresult demoWrite(const xlogrecord* pRecord, ptr pUserData)
{
	xstrview Message = pRecord->Message;

	return fwrite(Message.Data, 1u, Message.Size, (FILE*)pUserData) == Message.Size
		? XLOG_RESULT_WRITTEN : XLOG_RESULT_ERROR;
}



static bool demoFlush(ptr pUserData)
{
	return fflush((FILE*)pUserData) == 0;
}



/* 刷新成功后，已提交的消息应当可见。 */
static bool demoSubmit(xlogsink* pWrapper, xstrview Message)
{
	xlogger* pLogger = xrtLogCreate(XRT_STR_LITERAL("demo"), XLOG_TRACE);
	xlogrecord Record = { 0 };
	bool Ok;

	if ( pLogger == NULL ) return false;
	Record.Level = XLOG_INFO;
	Record.Message = Message;
	Ok = xrtLogAttach(pLogger, pWrapper) &&
		xrtLogSubmit(pLogger, &Record) == XLOG_RESULT_WRITTEN &&
		xrtLogFlush(pLogger);
	xrtLogFree(pLogger);
	return Ok;
}



static bool demoRing(xlogsink* pTarget)
{
	xlogringconfig Config;
	xlogringstats Stats;
	xlogsink* pRing;
	xerror* pError;
	bool Ok;

	if ( !xrtLogRingConfigInit(&Config) ) return false;
	pRing = xrtLogRing(pTarget, &Config);
	if ( pRing == NULL ) return false;
	Ok = xrtLogRingTarget(pRing) == pTarget &&
		demoSubmit(pRing, XRT_STR_LITERAL("hello ring\n")) &&
		xrtLogRingStats(pRing, &Stats) && Stats.Written == 1u;
	pError = xrtLogRingLastError(pRing);
	Ok = Ok && pError == NULL;
	xrtErrorFree(pError);
	xrtLogSinkFree(pRing);
	return Ok;
}



#if defined(XRT_FEATURE_LOGGER_ASYNC)
static bool demoAsync(xlogsink* pTarget)
{
	xlogasyncconfig Config;
	xlogasyncstats Stats;
	xlogsink* pAsync;
	xerror* pError;
	bool Ok;

	if ( !xrtLogAsyncConfigInit(&Config) ) return false;
	pAsync = xrtLogAsync(pTarget, &Config);
	if ( pAsync == NULL ) return false;
	Ok = xrtLogAsyncTarget(pAsync) == pTarget &&
		demoSubmit(pAsync, XRT_STR_LITERAL("hello async\n")) &&
		xrtLogAsyncStats(pAsync, &Stats) && Stats.Written == 1u;
	pError = xrtLogAsyncLastError(pAsync);
	Ok = Ok && pError == NULL;
	xrtErrorFree(pError);
	xrtLogSinkFree(pAsync);
	return Ok;
}
#endif



int main(void)
{
	xlogsinkconfig Config = { 0 };
	xlogsink* pTarget;
	bool Ok;

	Config.Name = XRT_STR_LITERAL("demo-stdout");
	Config.Level = XLOG_TRACE;
	Config.Write = demoWrite;
	Config.Flush = demoFlush;
	Config.UserData = stdout;
	pTarget = xrtLogSinkCreate(&Config);
	if ( pTarget == NULL ) return 1;
	Ok = demoRing(pTarget);
	#if defined(XRT_FEATURE_LOGGER_ASYNC)
		Ok = Ok && demoAsync(pTarget);
	#endif
	xrtLogSinkFree(pTarget);
	return Ok ? 0 : 1;
}
