#include "../test.h"

static xxlonvisitaction visitTag(const xxlonevent* pEvent, ptr pUserData)
{
	bool* pSeen = (bool*)pUserData;
	*pSeen = pEvent->Type == XXLON_EVENT_CUSTOM && pEvent->Value.Tag.Name.Size == 6 &&
		memcmp(pEvent->Value.Tag.Name.Data, "custom", 6) == 0;
	return XXLON_VISIT_NEXT;
}

int main(void)
{
	testRequire(xrtXlonValid(XRT_STR_LITERAL("[bytes(\"AQID\"),char(\"x\"),"
		"time(\"2000-01-01T00:00:00Z\"),float(\"nan\"),currency(\"-1.25\"),"
		"int128(\"-1\"),uint128(\"18446744073709551616\"),longcurrency(\"3.1415\")]")),
		"XLON scanner rejected built-in tags");
	testRequire(!xrtXlonValid(XRT_STR_LITERAL("bytes(\"!!!\")")) &&
		xrtErrorCode(xrtGetError()) == XXLON_ERROR_TAG, "malformed Base64 error");
	xrtClearError();
	testRequire(!xrtXlonValid(XRT_STR_LITERAL("custom(\"data\")")) &&
		xrtErrorCode(xrtGetError()) == XXLON_ERROR_UNSUPPORTED, "default custom tag policy");
	xrtClearError();

	xxlonreadconfig Config;
	xrtXlonReadConfigInit(&Config);
	Config.Flags = XXLON_READ_CUSTOM;
	bool Seen = false;
	testRequire(xrtXlonVisit(XRT_STR_LITERAL("custom(\"data\")"), &Config, visitTag, &Seen) ==
		XXLON_VISIT_DONE && Seen, "custom tag event without a DOM decoder");
	return 0;
}
