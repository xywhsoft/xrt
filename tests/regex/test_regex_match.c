#include "../test.h"



/* 验证搜索、非零起点和指定位置语义。 */
static void testRegexFind(void)
{
	xregex* pRegex = xrtRegexCompile(XRT_STR_LITERAL("(?<value>a|ab)"));
	xregexmatcher* pMatcher;
	xregexcapture Capture;

	testRequire(pRegex != NULL, "regex find pattern compile failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "regex matcher create failed");
	testRequire(
		xrtRegexMatcherFind(pMatcher, XRT_STR_LITERAL("a ab"), 2u) == XREGEX_MATCH,
		"regex find from nonzero position failed"
	);
	testRequire(
		xrtRegexMatcherCaptureNamed(pMatcher, XRT_STR_LITERAL("value"), &Capture) &&
		Capture.Matched &&
		(Capture.Span.Begin == 2u) &&
		(Capture.Span.End == 3u) &&
		(Capture.Text.Size == 1u) &&
		(Capture.Text.Data[0] == 'a'),
		"regex nonzero capture position mismatch"
	);
	testRequire(
		xrtRegexMatcherAt(pMatcher, XRT_STR_LITERAL("xxa"), 0u) == XREGEX_NONE,
		"regex at accepted a later match"
	);
	testRequire(
		xrtRegexMatcherAt(pMatcher, XRT_STR_LITERAL("xxa"), 2u) == XREGEX_MATCH,
		"regex at rejected an exact-position match"
	);
	testRequire(xrtRegexMatcherAt(pMatcher, XRT_STR_LITERAL("aba"), 0u) == XREGEX_MATCH &&
		xrtRegexMatcherNext(pMatcher) == XREGEX_NONE && !xrtRegexMatcherMatched(pMatcher) &&
		xrtRegexMatcherNext(pMatcher) == XREGEX_NONE,
		"at must end without searching for another match");
	testRequire(!xrtRegexMatcherCapture(pMatcher, 0, &Capture) &&
		xrtErrorKind(xrtGetError()) == XERR_STATE, "stale capture after at");
	xrtClearError();
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证 full match 不会被较短的高优先分支截断。 */
static void testRegexFull(void)
{
	xregex* pRegex = xrtRegexCompile(XRT_STR_LITERAL("(a|ab)"));
	xregexmatcher* pMatcher;
	xregexcapture Capture;

	testRequire(pRegex != NULL, "regex full pattern compile failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "regex full matcher create failed");
	testRequire(
		xrtRegexMatcherFull(pMatcher, XRT_STR_LITERAL("ab")) == XREGEX_MATCH,
		"regex full match did not try the complete alternative"
	);
	testRequire(
		xrtRegexMatcherCapture(pMatcher, 0, &Capture) &&
		(Capture.Span.Begin == 0) &&
		(Capture.Span.End == 2u),
		"regex full match span mismatch"
	);
	testRequire(xrtRegexMatcherNext(pMatcher) == XREGEX_NONE &&
		!xrtRegexMatcherMatched(pMatcher), "full retained a stale match");
	testRequire(
		xrtRegexMatcherFull(pMatcher, XRT_STR_LITERAL("aba")) == XREGEX_NONE,
		"regex full match accepted trailing input"
	);
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证未参与捕获与空捕获保持可区分。 */
static void testRegexOptionalCapture(void)
{
	xregex* pRegex = xrtRegexCompile(XRT_STR_LITERAL("(a)?b()"));
	xregexmatcher* pMatcher;
	xregexcapture Missing;
	xregexcapture Empty;

	testRequire(pRegex != NULL, "optional capture pattern compile failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "optional capture matcher create failed");
	testRequire(
		xrtRegexMatcherFull(pMatcher, XRT_STR_LITERAL("b")) == XREGEX_MATCH,
		"optional capture full match failed"
	);
	testRequire(
		xrtRegexMatcherCapture(pMatcher, 1, &Missing) &&
		!Missing.Matched &&
		(Missing.Text.Data == NULL) &&
		(Missing.Text.Size == 0),
		"unmatched capture state mismatch"
	);
	testRequire(
		xrtRegexMatcherCapture(pMatcher, 2, &Empty) &&
		Empty.Matched &&
		(Empty.Span.Begin == Empty.Span.End) &&
		(Empty.Text.Size == 0),
		"empty capture state mismatch"
	);
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证空匹配按 UTF-8 标量推进且不会在末尾循环。 */
static void testRegexNext(void)
{
	static const char arrText[] = { 'A', (char)0xC3, (char)0xA9 };
	xregex* pRegex = xrtRegexCompile(XRT_STR_LITERAL("(?:)"));
	xregexmatcher* pMatcher;
	xregexcapture Capture;

	testRequire(pRegex != NULL, "empty regex compile failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "empty regex matcher create failed");
	testRequire(
		xrtRegexMatcherFind(pMatcher, (xstrview){ arrText, sizeof(arrText) }, 0) == XREGEX_MATCH,
		"initial empty regex match failed"
	);
	testRequire(xrtRegexMatcherCapture(pMatcher, 0, &Capture) && (Capture.Span.Begin == 0), "initial empty span mismatch");
	testRequire(xrtRegexMatcherNext(pMatcher) == XREGEX_MATCH, "second empty regex match failed");
	testRequire(xrtRegexMatcherCapture(pMatcher, 0, &Capture) && (Capture.Span.Begin == 1u), "ASCII empty-match advance mismatch");
	testRequire(xrtRegexMatcherNext(pMatcher) == XREGEX_MATCH, "terminal empty regex match failed");
	testRequire(xrtRegexMatcherCapture(pMatcher, 0, &Capture) && (Capture.Span.Begin == 3u), "UTF-8 empty-match advance mismatch");
	testRequire(xrtRegexMatcherNext(pMatcher) == XREGEX_NONE, "terminal empty regex match repeated");
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证明示长度输入可包含零字节。 */
static void testRegexEmbeddedZero(void)
{
	const char arrText[] = { 'a', 0, 'b' };
	xregex* pRegex = xrtRegexCompile(XRT_STR_LITERAL("\\C"));
	xregexmatcher* pMatcher;
	xregexcapture Capture;

	testRequire(pRegex != NULL, "byte regex compile failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "byte regex matcher create failed");
	testRequire(
		xrtRegexMatcherFind(pMatcher, (xstrview){ arrText, sizeof(arrText) }, 1u) == XREGEX_MATCH,
		"embedded-zero regex match failed"
	);
	testRequire(
		xrtRegexMatcherCapture(pMatcher, 0, &Capture) &&
		(Capture.Span.Begin == 1u) &&
		(Capture.Span.End == 2u) &&
		(Capture.Text.Size == 1u) &&
		(Capture.Text.Data[0] == 0),
		"embedded-zero regex capture mismatch"
	);
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证无需持久 matcher 的常见便捷入口。 */
static void testRegexConvenience(void)
{
	testRequire(
		xrtRegexMatch(XRT_STR_LITERAL("\\bx\\b"), XRT_STR_LITERAL(" x!")) == XREGEX_MATCH &&
		xrtRegexMatch(XRT_STR_LITERAL("\\bx\\b"), XRT_STR_LITERAL("_x2")) == XREGEX_NONE &&
		xrtRegexMatch(XRT_STR_LITERAL("\\Bx\\B"), XRT_STR_LITERAL("_x2")) == XREGEX_MATCH &&
		xrtRegexMatch(XRT_STR_LITERAL("\\Bx\\B"), XRT_STR_LITERAL(" x!")) == XREGEX_NONE,
		"regex word and non-word boundary mismatch"
	);
	testRequire(
		xrtRegexMatch(XRT_STR_LITERAL("\\d+"), XRT_STR_LITERAL("id=42")) == XREGEX_MATCH,
		"one-shot regex search failed"
	);
	testRequire(
		xrtRegexFullMatch(XRT_STR_LITERAL("\\d+"), XRT_STR_LITERAL("42")) == XREGEX_MATCH,
		"one-shot regex full match failed"
	);
	testRequire(
		xrtRegexFullMatch(XRT_STR_LITERAL("\\d+"), XRT_STR_LITERAL("id=42")) == XREGEX_NONE,
		"one-shot regex full match accepted extra input"
	);
}



/* 验证忽略大小写后收敛到同一范围的分支不会重复加入 DFA 状态。 */
static void testRegexCaseFoldAlternative(void)
{
	xregexconfig Config;
	xregex* pRegex;
	xregexmatcher* pMatcher;
	xregexcapture Capture;

	xrtRegexConfigInit(&Config);
	Config.Flags = XREGEX_IGNORE_CASE;
	pRegex = xrtRegexCompileConfig(XRT_STR_LITERAL("abc|ABC"), &Config);
	testRequire(pRegex != NULL, "case-fold alternative compile failed");
	testRequire(
		xrtRegexTest(pRegex, XRT_STR_LITERAL("ABC")) == XREGEX_MATCH,
		"case-fold alternative DFA match failed"
	);
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "case-fold alternative matcher create failed");
	testRequire(
		xrtRegexMatcherFull(pMatcher, XRT_STR_LITERAL("abc")) == XREGEX_MATCH,
		"case-fold alternative full match failed"
	);
	testRequire(
		xrtRegexMatcherCapture(pMatcher, 0u, &Capture) &&
		Capture.Matched &&
		(Capture.Span.Begin == 0u) &&
		(Capture.Span.End == 3u),
		"case-fold alternative capture mismatch"
	);
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证内联标志不会串位，并确认尾随连字符按字面参与匹配。 */
static void testRegexInlineFlagAndClassDash(void)
{
	xregex* pRegex = xrtRegexCompile(XRT_STR_LITERAL("(?i-U:[a-]+)"));
	xregexmatcher* pMatcher;

	testRequire(pRegex != NULL, "inline flag and class dash pattern failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "inline flag matcher create failed");
	testRequire(
		xrtRegexMatcherFull(pMatcher, XRT_STR_LITERAL("A-a")) == XREGEX_MATCH,
		"inline flag cleared an unrelated flag or lost literal dash"
	);
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* 验证大量分支捕获的保存槽按元素容量线性增长。 */
static void testRegexCaptureSlotGrowth(void)
{
	char arrPattern[(128u * 4u) + 1u];
	char arrText[128u];
	xregex* pRegex;
	xregexmatcher* pMatcher;

	for ( size_t i = 0; i < 128u; i++ ) {
		memcpy(arrPattern + (i * 4u), "(a?)", 4u);
		arrText[i] = 'a';
	}
	arrPattern[128u * 4u] = 0;
	pRegex = xrtRegexCompile((xstrview){ arrPattern, 128u * 4u });
	testRequire(pRegex != NULL, "capture slot growth pattern compile failed");
	pMatcher = xrtRegexMatcherCreate(pRegex);
	testRequire(pMatcher != NULL, "capture slot growth matcher create failed");
	testRequire(
		xrtRegexMatcherFull(
			pMatcher,
			(xstrview){ arrText, sizeof(arrText) }
		) == XREGEX_MATCH,
		"capture slot growth match failed"
	);
	xrtRegexMatcherFree(pMatcher);
	xrtRegexRelease(pRegex);
}



/* DFA must retain an accepted span while a repetition scans past it. The
 * reverse pass used to lose that acceptance and assert on ordinary grep input. */
static void testRegexDfaAcceptedHistory(void)
{
	static const struct {
		cstr Pattern;
		cstr Text;
		size_t Begin;
		size_t End;
	} Cases[] = {
		{ "match .*", "\t\txrtahomatch Match;", 8u, 20u },
		{ "match .*", "xmatch x", 1u, 8u },
		{ "match .*", "xxmatch rest\ntrailing", 2u, 12u },
		{ "ab.*cd", "xxab--cd--tail", 2u, 8u },
		{ "a+b", "xxaaabZ", 2u, 6u },
		{ "a.*?", "xxabc", 2u, 3u },
		{ "a.*", "xxabc", 2u, 5u },
		{ "a|ab", "xxab", 2u, 3u },
		{ "ab|a", "xxab", 2u, 4u },
		{ "a*", "bbb", 0u, 0u },
		{ "match .*", "no match here\nmatch final", 3u, 13u },
		{ "^match .*", "xmatch x", SIZE_MAX, SIZE_MAX },
		{ "match .*", "unrelated", SIZE_MAX, SIZE_MAX }
	};
	for (size_t i = 0u; i < sizeof(Cases) / sizeof(Cases[0]); ++i) {
		xregex* Regex = xrtRegexCompile(xrtStrView(Cases[i].Pattern));
		xregexmatcher* Matcher;
		xregexcapture Capture;
		xstrview Text = xrtStrView(Cases[i].Text);
		xregexresult Expected = Cases[i].Begin == SIZE_MAX ? XREGEX_NONE : XREGEX_MATCH;
		testRequire(Regex != NULL, "DFA history compile failed");
		Matcher = xrtRegexMatcherCreate(Regex);
		testRequire(Matcher != NULL, "DFA history matcher create failed");
		for (size_t Repeat = 0u; Repeat < 3u; ++Repeat) {
			testRequire(xrtRegexTest(Regex, Text) == Expected, "DFA boolean result differs");
			testRequire(xrtRegexMatcherFind(Matcher, Text, 0u) == Expected,
				"DFA history search result differs");
			if (Expected == XREGEX_MATCH) {
				testRequire(xrtRegexMatcherCapture(Matcher, 0u, &Capture) && Capture.Matched &&
					Capture.Span.Begin == Cases[i].Begin && Capture.Span.End == Cases[i].End,
					"DFA history span differs");
			}
			testRequire(xrtRegexMatcherFind(Matcher, XRT_STR_LITERAL("ZZ"), 0u) ==
				(Cases[i].Begin == 0u && !strcmp(Cases[i].Pattern, "a*") ? XREGEX_MATCH : XREGEX_NONE),
				"DFA history cache leaked an earlier match");
		}
		xrtRegexMatcherFree(Matcher);
		xrtRegexRelease(Regex);
	}
}



/* 运行 matcher 层全部契约测试。 */
int main(void)
{
	testRegexFind();
	testRegexFull();
	testRegexOptionalCapture();
	testRegexNext();
	testRegexEmbeddedZero();
	testRegexConvenience();
	testRegexCaseFoldAlternative();
	testRegexInlineFlagAndClassDash();
	testRegexCaptureSlotGrowth();
	testRegexDfaAcceptedHistory();
	printf("[PASS] regex match\n");
	return 0;
}
