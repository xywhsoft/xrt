#include "../internal/xrt_jsonl.h"

#if defined(XRT_FEATURE_JSONL_READ)

/* 即使输入为空，也完整验证配置和底层记录配置。 */
bool __xrtJsonlReadConfigValid(const xjsonlreadconfig* pConfig)
{
	if ( pConfig == NULL ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( ((pConfig->Flags & ~XJSONL_READ_REJECT_EMPTY_LINES) != 0) ||
		 (pConfig->MaxInputBytes == 0) || (pConfig->MaxRecords == 0) ||
		 (pConfig->MaxTotalValues == 0) ||
		 (pConfig->Reserved[0] != 0) || (pConfig->Reserved[1] != 0) ||
		 (pConfig->Reserved[2] != 0) || (pConfig->Reserved[3] != 0) ) {
		__xrtTextLinesError(&__xrtJsonlFormat, XTEXT_LINES_CONFIG, XERR_ARGUMENT,
			"read", "invalid JSONL read configuration", NULL, false);
		return false;
	}
	if ( !__xrtJsonReadConfigValid(&pConfig->Record) ) {
		__xrtTextLinesError(&__xrtJsonlFormat, XTEXT_LINES_CONFIG, XERR_ARGUMENT,
			"read", "invalid record read configuration", NULL, true);
		return false;
	}
	return true;
}
#endif

#if defined(XRT_FEATURE_JSONL_SCAN)
XRT_API void xrtJsonlReadConfigInit(xjsonlreadconfig* pConfig)
{
	if ( pConfig == NULL ) {
		__xrtErrorSetInvalidArgument();
		return;
	}
	memset(pConfig, 0, sizeof(*pConfig));
	xrtJsonReadConfigInit(&pConfig->Record);
	pConfig->MaxInputBytes = XJSON_INPUT_DEFAULT;
	pConfig->MaxRecords = XJSON_CONTAINER_DEFAULT;
	pConfig->MaxTotalValues = XJSON_VALUES_DEFAULT;
}

static xtextlinesreadconfig __xrtJsonlTextConfig(const xjsonlreadconfig* pConfig)
{
	return (xtextlinesreadconfig){
		.RejectEmpty = (pConfig->Flags & XJSONL_READ_REJECT_EMPTY_LINES) != 0,
		.MaxInputBytes = pConfig->MaxInputBytes,
		.MaxLineBytes = pConfig->Record.MaxInputBytes,
		.MaxRecords = pConfig->MaxRecords,
		.MaxTotalValues = pConfig->MaxTotalValues,
		.MaxTotalDecodedBytes = SIZE_MAX,
		.Record = &pConfig->Record
	};
}

static xtextlinesrecordresult __xrtJsonlRecordValidate(
	xstrview Text, const void* pConfig, xtextvaluebudget* pBudget, ptr pState
)
{
	(void)pState;
	return __xrtJsonValidateBudget(Text, (const xjsonreadconfig*)pConfig, pBudget)
		? XTEXT_LINES_RECORD_OK : XTEXT_LINES_RECORD_INVALID;
}

XRT_API bool xrtJsonlValid(xstrview Text)
{
	xjsonlreadconfig Config;
	xrtJsonlReadConfigInit(&Config);
	xtextlinesreadconfig Lines = __xrtJsonlTextConfig(&Config);
	return __xrtTextLinesValidate(Text, &Lines, &__xrtJsonlFormat, __xrtJsonlRecordValidate);
}
#endif

#if defined(XRT_FEATURE_JSONL_READ)
static xtextlinesrecordresult __xrtJsonlRecordRead(
	xstrview Text, const void* pConfig, xtextvaluebudget* pBudget, ptr pState
)
{
	xvalue* pItem = __xrtJsonReadBudget(Text, (const xjsonreadconfig*)pConfig, pBudget);
	return __xrtTextLinesAppend((xtextlinesdom*)pState, pItem);
}

XRT_API xvalue* xrtJsonlRead(
	xstrview Text, const xjsonlreadconfig* pConfig
)
{
	xjsonlreadconfig Snapshot;
	xtextlinesreadconfig Config;
	if ( !__xrtJsonlReadConfigValid(pConfig) ) {
		return NULL;
	}
	Snapshot = *pConfig;
	Config = __xrtJsonlTextConfig(&Snapshot);
	return __xrtTextLinesRead(Text, &Config, &__xrtJsonlFormat, __xrtJsonlRecordRead);
}

XRT_API xvalue* xrtJsonlParse(xstrview Text)
{
	xjsonlreadconfig Config;
	xrtJsonlReadConfigInit(&Config);
	return xrtJsonlRead(Text, &Config);
}

#endif

