#include "../test.h"



/* 记录一次公共调用触发的错误通知数量。 */
static void testTimeErrorHandler(const xerror* pError, ptr pUserData)
{
	int* pCount = (int*)pUserData;

	(void)pError;
	(*pCount)++;
}



/* 自定义格式必须支持计长、有界写入和超过旧版固定上限的长格式。 */
static void testTimeFormatBuffers(void)
{
	char arrAlias[32];
	char arrSmall[8];
	char arrFormat[300];
	xdatetime tDateTime;
	xstrview tFormat;
	xtime iTime;
	size_t iSize;
	str sText;

	testRequire(xrtDateTime(2024, 2, 29, 23, 58, 57, 654, &iTime),
		"format source construction failed");
	iSize = xrtTimeWrite(NULL, 0, iTime, 8 * 3600,
		XRT_STR_LITERAL("%F %T.%f %:z"));
	testRequire(iSize == 30, "format size query is wrong");
	testRequire(xrtTimeWrite(arrSmall, sizeof(arrSmall), iTime, 8 * 3600,
		XRT_STR_LITERAL("%F %T.%f %:z")) == iSize,
		"bounded format returned the wrong size");
	testRequire((arrSmall[sizeof(arrSmall) - 1] == '\0') &&
		(strcmp(arrSmall, "2024-03") == 0), "bounded format was not terminated");
	sText = xrtTimeFormat(iTime, 0,
		XRT_STR_LITERAL("%Y/%-m/%-d %-H:%-M:%-S %P"));
	testRequire((sText != NULL) &&
		(strcmp(sText, "2024/2/29 23:58:57 pm") == 0),
		"no-padding or lowercase AM/PM format failed");
	xrtFree(sText);

	for ( size_t i = 0; i < 100; i++ ) {
		arrFormat[(i * 3)] = '%';
		arrFormat[(i * 3) + 1] = 'Y';
		arrFormat[(i * 3) + 2] = '|';
	}
	tFormat.Data = arrFormat;
	tFormat.Size = sizeof(arrFormat);
	sText = xrtTimeFormat(iTime, 0, tFormat);
	testRequire((sText != NULL) && (strlen(sText) == 500),
		"long format retained a legacy token or output limit");
	xrtFree(sText);

	testRequire(xrtTimeSplitAt(iTime, 1, &tDateTime),
		"second offset split failed");
	arrSmall[0] = 'x';
	testRequire(xrtDateTimeWrite(arrSmall, sizeof(arrSmall), &tDateTime,
		XRT_STR_LITERAL("%z")) == XRT_NPOS,
		"lossy second offset format was accepted");
	testRequire(arrSmall[0] == '\0', "failed format left partial output");

	arrSmall[0] = 'x';
	testRequire(xrtTimeWrite(arrSmall, sizeof(arrSmall), iTime, 0,
		XRT_STR_LITERAL("%:Y")) == XRT_NPOS,
		"invalid colon modifier was accepted");
	testRequire(arrSmall[0] == '\0', "invalid format left partial output");

	arrSmall[0] = 'x';
	testRequire(xrtTimeWrite(arrSmall, sizeof(arrSmall), iTime, 0,
		XRT_STR_LITERAL("%-p")) == XRT_NPOS,
		"invalid no-padding modifier was accepted");
	testRequire(arrSmall[0] == '\0',
		"invalid no-padding format left partial output");

	memcpy(arrAlias, "%F", 3);
	testRequire(xrtTimeWrite(arrAlias, sizeof(arrAlias), iTime, 0,
		(xstrview){ arrAlias, 2 }) == XRT_NPOS,
		"aliased time format and output were accepted");
	testRequire(strcmp(arrAlias, "%F") == 0,
		"alias rejection modified the format buffer");

	memcpy(arrAlias, "%Y", 3);
	testRequire(xrtDateTimeWrite(arrAlias, sizeof(arrAlias), &tDateTime,
		(xstrview){ arrAlias, 2 }) == XRT_NPOS,
		"aliased date-time format and output were accepted");
	testRequire(strcmp(arrAlias, "%Y") == 0,
		"date-time alias rejection modified the format buffer");
}



/* 自定义解析必须完整消费输入，并验证派生日期字段。 */
static void testTimeCustomParse(void)
{
	xdatetime tDateTime;
	xtime iTime = 17;
	xtime iExpected;
	xtime iExtended;
	xtime iParsedExtended;
	int iHandlerCount = 0;
	str sExtended;

	testRequire(xrtTimeParse(XRT_STR_LITERAL("2024-02-29 11:58:57 PM +08:30"),
		XRT_STR_LITERAL("%F %I:%M:%S %p %:z"), &iTime),
		"custom time parse failed");
	testRequire(xrtDateTime(2024, 2, 29, 15, 28, 57, 0, &iExpected) &&
		(iTime == iExpected), "12-hour or offset parse is wrong");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("2024/2/9 3:4:5 pm"),
		XRT_STR_LITERAL("%Y/%-m/%-d %-I:%-M:%-S %P"), &iTime),
		"no-padding time parse failed");
	testRequire(xrtDateTime(2024, 2, 9, 15, 4, 5, 0, &iExpected) &&
		(iTime == iExpected), "no-padding time parse value is wrong");

	testRequire(xrtDateTimeParse(XRT_STR_LITERAL("Thu 2024-060 Q1"),
		XRT_STR_LITERAL("%a %Y-%j Q%q"), &tDateTime),
		"derived date parse failed");
	testRequire((tDateTime.Month == 2) && (tDateTime.Day == 29) &&
		(tDateTime.Weekday == XTIME_THURSDAY), "derived fields are wrong");

	testRequire(xrtDate(-12345, 6, 7, &iExtended),
		"extended-year source construction failed");
	sExtended = xrtTimeFormat(
		iExtended, 0, XRT_STR_LITERAL("%F"));
	testRequire((sExtended != NULL) &&
		(strcmp(sExtended, "-12345-06-07") == 0),
		"extended-year %F format failed");
	testRequire(xrtTimeParse(
		(xstrview){ sExtended, strlen(sExtended) },
		XRT_STR_LITERAL("%F"), &iParsedExtended) &&
		(iParsedExtended == iExtended),
		"extended-year %F did not roundtrip");
	xrtFree(sExtended);

	/* 年份紧邻复合时间或空格填充的日期时，不能吞掉后续数字。 */
	testRequire(xrtTimeParse(XRT_STR_LITERAL("202413:14:15"), XRT_STR_LITERAL("%Y%T"), &iParsedExtended) &&
		xrtYear(iParsedExtended) == 2024 && xrtHour(iParsedExtended) == 13 &&
		xrtMinute(iParsedExtended) == 14 && xrtSecond(iParsedExtended) == 15, "compact year and time");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("202413:14"), XRT_STR_LITERAL("%Y%R"), &iParsedExtended) &&
		xrtHour(iParsedExtended) == 13 && xrtMinute(iParsedExtended) == 14, "compact short time");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("202419"), XRT_STR_LITERAL("%Y%e"), &iParsedExtended) &&
		xrtDay(iParsedExtended) == 19, "compact year and day");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("20249"), XRT_STR_LITERAL("%Y%-e"), &iParsedExtended) &&
		xrtDay(iParsedExtended) == 9, "compact unpadded day");

	xrtSetErrorHandler(testTimeErrorHandler, &iHandlerCount);
	testRequire(!xrtTimeParse(XRT_STR_LITERAL("2024-02-30"),
		XRT_STR_LITERAL("%F"), &iTime), "invalid complete input was accepted");
	xrtSetErrorHandler(NULL, NULL);
	testRequire((iTime == iExpected) && (iHandlerCount == 1),
		"parse failure modified output or notified more than once");
	testRequire((xrtGetError() != NULL) &&
		(xrtErrorCode(xrtGetError()) == XTIME_ERROR_PARSE),
		"custom parse reported the wrong final error");

	iHandlerCount = 0;
	xrtSetErrorHandler(testTimeErrorHandler, &iHandlerCount);
	testRequire(!xrtTimeParse(XRT_STR_LITERAL("2024"),
		XRT_STR_LITERAL("%:Y"), &iTime),
		"malformed parse format was accepted");
	xrtSetErrorHandler(NULL, NULL);
	testRequire((iTime == iExpected) && (iHandlerCount == 1),
		"malformed format modified output or notified more than once");
	testRequire((xrtGetError() != NULL) &&
		(xrtErrorCode(xrtGetError()) == XTIME_ERROR_FORMAT),
		"malformed parse format reported a text mismatch");
}



/* RFC 3339 必须无损处理偏移和毫秒，并严格拒绝协议外字段。 */
static void testRFC3339(void)
{
	char arrText[64];
	xtime iTime;
	xtime iExpected;
	str sText;

	testRequire(xrtTimeParseRFC3339(
		XRT_STR_LITERAL("1994-11-06T08:49:37Z"), &iTime),
		"RFC 3339 known vector failed");
	testRequire(xrtDateTime(1994, 11, 6, 8, 49, 37, 0, &iExpected) &&
		(iTime == iExpected), "RFC 3339 UTC value is wrong");

	testRequire(xrtTimeParseRFC3339(
		XRT_STR_LITERAL("2024-01-02T03:04:05.123456789+08:30"), &iTime),
		"RFC 3339 fractional offset parse failed");
	testRequire(xrtDateTime(2024, 1, 1, 18, 34, 5, 123, &iExpected) &&
		(iTime == iExpected), "RFC 3339 fraction truncation is wrong");
	sText = xrtTimeRFC3339(iTime, 8 * 3600 + 30 * 60);
	testRequire((sText != NULL) &&
		(strcmp(sText, "2024-01-02T03:04:05.123+08:30") == 0),
		"RFC 3339 canonical format is wrong");
	xrtFree(sText);

    testRequire(xrtTimeParseRFC3339(XRT_STR_LITERAL("0000-12-31T23:59:59.9999Z"), &iTime) && iTime == -1,
        "BCE fractional parsing crossed the civil epoch");
    testRequire(xrtTimeWriteRFC3339(arrText, sizeof(arrText), -1, 0) != XRT_NPOS &&
        strcmp(arrText, "0000-12-31T23:59:59.999Z") == 0,
        "BCE RFC3339 roundtrip failed");
    testRequire(xrtTimeWriteHTTPDate(arrText, sizeof(arrText), -1) == XRT_NPOS,
        "HTTP date accepted an unsupported BCE year");

	iTime = 71;
	testRequire(!xrtTimeParseRFC3339(
		XRT_STR_LITERAL("2016-12-31T23:59:60Z"), &iTime) && (iTime == 71),
		"unsupported leap second was accepted");
	testRequire(xrtTimeWriteRFC3339(arrText, sizeof(arrText), 0, 1) == XRT_NPOS,
		"RFC 3339 silently discarded offset seconds");
}



/* HTTP-date 必须覆盖规范格式和两种历史兼容格式，并校验星期。 */
static void testHTTPDate(void)
{
	const xtime iKnown = XRT_TIME_UNIX_EPOCH + INT64_C(784111777) * XRT_TIME_SECOND;
	xtime iTime = 0;
	str sText = xrtTimeHTTPDate(iKnown + 654);

	testRequire((sText != NULL) &&
		(strcmp(sText, "Sun, 06 Nov 1994 08:49:37 GMT") == 0),
		"HTTP-date canonical format is wrong");
	xrtFree(sText);
	testRequire(xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("Sun, 06 Nov 1994 08:49:37 GMT"), &iTime) &&
		(iTime == iKnown), "IMF-fixdate parse failed");
	testRequire(xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("Sunday, 06-Nov-94 08:49:37 GMT"), &iTime) &&
		(iTime == iKnown), "RFC 850 date parse failed");
	testRequire(xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("Sun Nov  6 08:49:37 1994"), &iTime) &&
		(iTime == iKnown), "asctime date parse failed");
	testRequire(xrtTimeTryParseHTTPDate(
		XRT_STR_LITERAL("Sun, 06 Nov 1994 08:49:37 GMT"), &iTime) &&
		(iTime == iKnown), "HTTP-date try-parse failed");

	iTime = 23;
	xrtClearError();
	testRequire(!xrtTimeTryParseHTTPDate(
		XRT_STR_LITERAL("invalid"), &iTime
	) && (iTime == 23) && (xrtGetError() == NULL),
		"HTTP-date try-parse changed output or thread error");
	testRequire(!xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("Mon, 06 Nov 1994 08:49:37 GMT"), &iTime) &&
		(iTime == 23), "HTTP-date weekday mismatch was accepted");
	testRequire(!xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("sun, 06 Nov 1994 08:49:37 GMT"), &iTime) &&
		(iTime == 23), "HTTP-date accepted a lowercase weekday");
	testRequire(!xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("Sun, 06 nov 1994 08:49:37 GMT"), &iTime) &&
		(iTime == 23), "HTTP-date accepted a lowercase month");
	testRequire(!xrtTimeParseHTTPDate(
		XRT_STR_LITERAL("Sun, 06 Nov 1994 08:49:37 gmt"), &iTime) &&
		(iTime == 23), "HTTP-date accepted a lowercase GMT literal");
}



/* 便捷解析只按明确形状分派，不接受前缀或后缀。 */
static void testTimeParseAnyShapes(void)
{
	xtime iTime;
	xtime iExpected;

	testRequire(xrtDateTime(2024, 2, 29, 23, 58, 57, 0, &iExpected),
		"parse-any expected value failed");
	testRequire(xrtTimeParseAny(XRT_STR_LITERAL("20240229235857"), &iTime) &&
		(iTime == iExpected), "compact parse-any failed");
	testRequire(xrtTimeParseAny(XRT_STR_LITERAL("2024/02/29 23:58:57"), &iTime) &&
		(iTime == iExpected), "slash parse-any failed");
	testRequire(xrtTimeParseAny(XRT_STR_LITERAL("2024.02.29 23:58:57"), &iTime) &&
		(iTime == iExpected), "dot parse-any failed");
	testRequire(xrtTimeParseAny(XRT_STR_LITERAL("20240229 235857"), &iTime) &&
		(iTime == iExpected), "split compact parse-any failed");
	testRequire(!xrtTimeParseAny(XRT_STR_LITERAL("2024-02-29 trailing"), &iTime),
		"parse-any accepted an unsupported suffix");
}



/* 重复字段按解析值核对，包括复合占位符、短年份和时区。 */
static void testTimeRepeatedFields(void)
{
	static const struct { const char* Text; const char* Format; } Cases[] = {
		{ "2024-02-30 29", "%F %d" }, { "2024-02-28 03", "%F %m" },
		{ "25:61:61 12:34:56", "%T %T" }, { "2001 2002", "%Y %Y" },
		{ "1999 98", "%Y %y" }, { "Feb 03", "%b %m" }, { "Z -01:00", "%z %:z" },
		{ "Thu 3", "%a %w" }, { "123 234", "%f %f" }, { "12 AM PM", "%I %p %p" },
		{ "15 04 PM", "%H %I %p" }, { "00 PM", "%H %p" }, { "12 AM", "%H %P" },
		{ "11 12", "%H %I" }, { "03", "%I" }, { "PM", "%p" }, { "00 00", "%H %I" },
		{ "01:02 01:03:00", "%R %T" }, { "2024 060 061", "%Y %j %j" }
	};
	xtime t = 77;
	for ( size_t i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i ) {
		xstrview Text = { Cases[i].Text, strlen(Cases[i].Text) };
		xstrview Format = { Cases[i].Format, strlen(Cases[i].Format) };
		testRequire(!xrtTimeParse(Text, Format, &t) && t == 77 &&
			xrtErrorCode(xrtGetError()) == XTIME_ERROR_PARSE, "conflicting time fields");
		xrtClearError();
	}
	testRequire(xrtTimeParse(XRT_STR_LITERAL("20242024"), XRT_STR_LITERAL("%Y%Y"), &t) &&
		xrtTimeParse(XRT_STR_LITERAL("20242024-02-19"), XRT_STR_LITERAL("%Y%F"), &t) &&
		xrtYear(t) == 2024 && xrtDay(t) == 19, "adjacent repeated years");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("99 1999-02-03 Feb 03 12:34 12:34:56 -0100 -01:00"),
		XRT_STR_LITERAL("%y %F %b %d %R %T %z %:z"), &t) &&
		xrtYear(t) == 1999 && xrtHour(t) == 13, "matching repeated time fields");
}



/* 两种小时制的重复字段应按同一时刻交叉核对。 */
static void testTimeHourAgreement(void)
{
	static const char* const formats[] = {
		"%F %T %I %p", "%F %T %P", "%F %-I:%M:%S %p %T", "%F %I %H:%M:%S"
	};
	for ( size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i ) {
		xstrview Format = { formats[i], strlen(formats[i]) };
		for ( int h = 0; h < 24; ++h ) {
			xtime t, parsed;
			char text[64];
			testRequire(xrtDateTime(2024, 2, 29, h, 13, 24, 0, &t), "make time");
			size_t n = xrtTimeWrite(text, sizeof(text), t, 0, Format);
			testRequire(n < sizeof(text) && xrtTimeParse((xstrview){text, n}, Format, &parsed) &&
				parsed == t, "mixed hour fields disagreed");
		}
	}
}



/* 空格、年份符号和字面分隔符都可能紧接同一段数字。 */
static void testTimeNumericBoundary(xtime t, xstrview format)
{
	char text[64];
	xtime parsed;
	size_t n = xrtTimeWrite(text, sizeof(text), t, 0, format);
	testRequire(n < sizeof(text) && xrtTimeParse((xstrview){text, n}, format, &parsed) &&
		parsed == t, "separator mistaken for padding or year sign");
}



/* 无填充数字必须保留固定后缀，无法确定宽度时保持输出不变。 */
static void testTimeAdjacentDigits(void)
{
	const xstrview Format = XRT_STR_LITERAL("%Y-%-m%d");
	xtime t = 0;
	for ( int m = 1; m <= 12; ++m ) {
		for ( int d = 1; d <= xrtDaysInMonth(2024, m); ++d ) {
			xtime original;
			testRequire(xrtDate(2024, m, d, &original), "make calendar date");
			str text = xrtTimeFormat(original, 0, Format);
			testRequire(text && xrtTimeParse((xstrview){ text, strlen(text) }, Format, &t) &&
				t == original, "no-pad month swallowed fixed day");
			xrtFree(text);
		}
	}
	testRequire(xrtTimeParse(XRT_STR_LITERAL("202400112"), XRT_STR_LITERAL("%Y0%m%d"), &t) &&
		xrtYear(t) == 2024 && xrtMonth(t) == 1 && xrtDay(t) == 12, "year digit literal");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("20241-10203"), XRT_STR_LITERAL("%Y1-%-H%M%S"), &t) &&
		xrtYear(t) == 2024 && xrtHour(t) == 1 && xrtMinute(t) == 2 && xrtSecond(t) == 3,
		"fixed time suffix");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("1 2 303:05"), XRT_STR_LITERAL("%-m%e %-H%R"), &t)
		&& xrtDay(t) == 2 && xrtMinute(t) == 5, "space padding and composite time");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("2024-12"), XRT_STR_LITERAL("%Y-%-m%-d"), &t)
		&& xrtMonth(t) == 1 && xrtDay(t) == 2, "two one-digit fields");
	testRequire(xrtTimeParse(XRT_STR_LITERAL("2024-1112"), XRT_STR_LITERAL("%Y-%-m%-d"), &t)
		&& xrtMonth(t) == 11 && xrtDay(t) == 12, "two two-digit fields");
	testRequire(xrtDateTime(2024, 1, 12, 2, 0, 0, 0, &t), "make two-digit day");
	testTimeNumericBoundary(t, XRT_STR_LITERAL("%-m%-H%e %Y"));
	testRequire(xrtDateTime(2024, 11, 2, 12, 0, 0, 0, &t), "make padded day");
	testTimeNumericBoundary(t, XRT_STR_LITERAL("%-m%-H%e %Y"));
	for ( int sign = -1; sign <= 1; sign += 2 ) {
		int base = sign < 0 ? 10 : 0;
		testRequire(xrtDateTime(sign * 2024, base + 1, base + 2, base + 3, base + 4, 5, 0, &t),
			"make signed year");
		testTimeNumericBoundary(t, XRT_STR_LITERAL("%-m%-d%-H%-M%Y-%S"));
		testTimeNumericBoundary(t, XRT_STR_LITERAL("%-m%-d%-H%-M%F %S"));
	}
	t = 77;
	testRequire(!xrtTimeParse(XRT_STR_LITERAL("2024-112"), XRT_STR_LITERAL("%Y-%-m%-d"), &t)
		&& t == 77 && xrtErrorCode(xrtGetError()) == XTIME_ERROR_PARSE, "ambiguous date");
	xrtClearError();
}



/* 执行格式化、严格解析与协议日期测试。 */
int main(void)
{
	testTimeFormatBuffers();
	testTimeCustomParse();
	testTimeRepeatedFields();
	testTimeHourAgreement();
	testTimeAdjacentDigits();
	testRFC3339();
	testHTTPDate();
	testTimeParseAnyShapes();
	return 0;
}
