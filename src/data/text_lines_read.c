#include "../internal/xrt_text_lines.h"

#if defined(XRT_FEATURE_JSONL_SCAN) || defined(XRT_FEATURE_XLONL_SCAN)

/* 分隔符由扫描器处理；空白只接受 JSON 的 ASCII 空格、Tab、CR。 */
static bool __xrtTextLinesBlank(xstrview Text)
{
	for ( size_t i = 0; i < Text.Size; i++ ) {
		if ( (Text.Data[i] != ' ') && (Text.Data[i] != '\t') && (Text.Data[i] != '\r') ) {
			return false;
		}
	}
	return true;
}

static bool __xrtTextLinesInputValid(
	xstrview Text, const xtextlinesreadconfig* pConfig,
	const xtextlinesformat* pFormat
)
{
	if ( (Text.Data == NULL) && (Text.Size != 0) ) {
		__xrtErrorSetInvalidArgument();
		return false;
	}
	if ( Text.Size > pConfig->MaxInputBytes ) {
		__xrtTextLinesError(pFormat, XTEXT_LINES_LIMIT, XERR_RANGE,
			"read", "input exceeds total byte limit", NULL, false);
		return false;
	}
	return true;
}

/* 逐行借用输入；扫描器负责累计预算、错误位置与原因链。 */
static bool __xrtTextLinesVisit(
	xstrview Text, const xtextlinesreadconfig* pConfig, const xtextlinesformat* pFormat,
	xtextlinesrecordproc Visit, ptr pState
)
{
	size_t iStart = 0;
	xtextlineslocation Location = { 0, 1, 1, 0 };
	xtextvaluebudget Budget = { pConfig->MaxTotalValues, pConfig->MaxTotalDecodedBytes };

	while ( iStart < Text.Size ) {
		const char* pLf = (const char*)memchr(Text.Data + iStart, '\n', Text.Size - iStart);
		size_t iEnd = pLf != NULL ? (size_t)(pLf - Text.Data) : Text.Size;
		size_t iSize = iEnd - iStart;
		xstrview Record;
		Location.Offset = iStart;
		Location.Column = 1;
		if ( (pLf != NULL) && (iSize != 0) && (Text.Data[iEnd - 1] == '\r') ) {
			iSize--;
		}
		Record = (xstrview){ Text.Data + iStart, iSize };
		if ( iSize > pConfig->MaxLineBytes ) {
			__xrtTextLinesError(pFormat, XTEXT_LINES_LIMIT, XERR_RANGE,
				"read", "line exceeds record byte limit", &Location, false);
			return false;
		}
		if ( __xrtTextLinesBlank(Record) ) {
			if ( pConfig->RejectEmpty ) {
				__xrtTextLinesError(pFormat, XTEXT_LINES_SYNTAX, XERR_PROTOCOL,
					"read", "empty lines are rejected by configuration", &Location, false);
				return false;
			}
		} else {
			if ( Location.RecordIndex >= pConfig->MaxRecords ) {
				__xrtTextLinesError(pFormat, XTEXT_LINES_LIMIT, XERR_RANGE,
					"read", "record count exceeds configured limit", &Location, false);
				return false;
			}
			xtextlinesrecordresult Result = Visit(Record, pConfig->Record, &Budget, pState);
			if ( Result == XTEXT_LINES_RECORD_INVALID ) {
				size_t iOffset, iLine, iColumn;
				const xerror* pError = xrtGetError();
				if ( (pError != NULL) && __xrtTextValueErrorLocation(pError, pFormat->RecordDomain,
					&iOffset, &iLine, &iColumn) && (iOffset <= iSize) ) {
					Location.Offset += iOffset;
					Location.Column += iOffset;
				}
				__xrtTextLinesError(pFormat,
					(pError != NULL && xrtErrorKind(pError) == XERR_RANGE)
						? XTEXT_LINES_LIMIT : XTEXT_LINES_RECORD,
					XERR_PROTOCOL, "read", "record could not be decoded", &Location, true);
				return false;
			}
			if ( Result == XTEXT_LINES_RECORD_APPEND_FAILED ) {
				__xrtTextLinesError(pFormat, XTEXT_LINES_RECORD, XERR_STATE,
					"read", "record could not be added to array", &Location, true);
				return false;
			}
			Location.RecordIndex++;
		}
		if ( pLf == NULL ) {
			break;
		}
		iStart = iEnd + 1;
		Location.Line++;
	}
	return true;
}

bool __xrtTextLinesValidate(
	xstrview Text, const xtextlinesreadconfig* pConfig,
	const xtextlinesformat* pFormat, xtextlinesrecordproc Visit
)
{
	return __xrtTextLinesInputValid(Text, pConfig, pFormat) &&
		__xrtTextLinesVisit(Text, pConfig, pFormat, Visit, NULL);
}
#endif

#if defined(XRT_FEATURE_JSONL_READ) || defined(XRT_FEATURE_XLONL_READ)
xvalue* __xrtTextLinesRead(
	xstrview Text, const xtextlinesreadconfig* pConfig,
	const xtextlinesformat* pFormat, xtextlinesrecordproc Visit
)
{
	xtextlinesdom Dom = { 0 };
	if ( !__xrtTextLinesInputValid(Text, pConfig, pFormat) ) {
		return NULL;
	}
	Dom.Array = xrtValueArray();
	if ( Dom.Array == NULL ) {
		return NULL;
	}
	if ( !__xrtTextLinesVisit(Text, pConfig, pFormat, Visit, &Dom) ) {
		xerror* pError = xrtTakeError();
		xrtValueRelease(Dom.Item);
		xrtValueRelease(Dom.Array);
		__xrtErrorRestoreOwned(pError);
		return NULL;
	}
	return Dom.Array;
}
#endif
