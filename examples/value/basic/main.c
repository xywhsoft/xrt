#include <stdio.h>
#include <string.h>
#include <xrt.h>

/*
 * 范例：value/basic —— xvalue 全类型速览：构造、精确读取与判定
 * ----------------------------------------------------------------
 * 演示 API：
 *   构造族   Int / Float / String / Bytes / Time / Pointer / Bool / Null
 *   精确读取 GetInt / GetFloat / GetString / GetBytes / GetTime /
 *            GetPointer / GetBool（类型不符即失败，不做隐式转换）
 *   判定族   ValueType / Is / IsNumber / IsContainer / Truthy
 *   数值相等 ScalarEqual：2 与 2.0 跨类型相等（宽松数值语义）
 *   哈希     ValueHash：与 ScalarEqual 一致——int 2 与 float 2.0 同哈希
 *   ValueTypeName  类型枚举 → 小写类型名（序列化/调试用）
 * 模块宏：XRT_MODULE_VALUE
 * 从仓库根目录运行 python tools/build.py --compiler gcc --suite value
 * 预期输出：
 *   xrt value API v2
 *   time type: time
 *
 * 精确 Getter 的哲学："读什么类型就给什么类型的出参"——
 *   GetInt 不会悄悄收下 float（要数值宽容用 ScalarEqual）。
 *   这是配置解析场景防类型混乱的第一道闸。
 *   Null 是进程级单例：每次返回同一指针（可安全 == 比较）。
 */





/* 已有末尾零的 XRT 缓冲可以直接交给 Value，内嵌零仍计入长度。 */
static bool exampleValueStringTake(void)
{
	str sText = xrtMalloc(4u);
	if ( sText == NULL ) {
		return false;
	}
	memcpy(sText, "a\0b", 4u);
	const char* pOriginal = sText;
	xvalue* pValue = xrtValueStringTakeTerminated(&sText, 3u);
	xstrview Text;
	bool bValid = pValue && !sText && xrtValueGetString(pValue, &Text) &&
		Text.Data == pOriginal && Text.Size == 3u && Text.Data[2] == 'b';
	xrtFree(sText); /* 失败时仍由调用方释放，成功时 sText 已清空。 */
	xrtValueRelease(pValue);
	return bValid;
}

static bool exampleValueCurrency(void)
{
	xvalue* pAmount = xrtValueCurrency(31415);
	xcurrency Amount;
	bool bMatches = pAmount && xrtValueGetCurrency(pAmount, &Amount) &&
		(Amount == 31415);

	xrtValueRelease(pAmount);
	return bMatches;
}

static bool exampleValueWide(void)
{
	xint128 Signed;
	xuint128 Unsigned;
	xlongcurrency Amount;
	xvalue* pSigned = xrtValueInt128(&(xint128){ 3, 1 });
	xvalue* pUnsigned = xrtValueUInt128(&(xuint128){ 5, 1 });
	xvalue* pAmount = xrtValueLongCurrency(&(xlongcurrency){ { 7, 1 } });
	bool bRead = xrtValueGetInt128(pSigned, &Signed) &&
		xrtValueGetUInt128(pUnsigned, &Unsigned) &&
		xrtValueGetLongCurrency(pAmount, &Amount);
	xrtValueRelease(pAmount);
	xrtValueRelease(pUnsigned);
	xrtValueRelease(pSigned);
	return bRead && Signed.High == 1 && Signed.Low == 3 && Unsigned.High == 1 &&
		Unsigned.Low == 5 && Amount.Raw.High == 1 && Amount.Raw.Low == 7;
}



/* 演示全部基础标量、精确 Getter、类型查询、哈希和数值相等。 */
int main(void)
{
	unsigned char arrBytes[] = { 1, 2, 3 };
	int iMarker = 0;
	xvalue* arrValues[] = {
		xrtValueInt(2),
		xrtValueFloat(2.0),
		xrtValueStringConcat(XRT_STR_LITERAL("x"), XRT_STR_LITERAL("rt")),
		xrtValueBytes((xbytesview){ arrBytes, sizeof(arrBytes) }),
		xrtValueTime((xtime)1234567),
		xrtValuePointer(&iMarker)
	};
	xvalue* pTrue = xrtValueBool(true);
	xstrview Name;
	xbytesview Data;
	int64 iVersion;
	double fVersion;
	xtime Time;
	ptr pPointer;
	bool bTrue;
	uint64 iIntHash;
	uint64 iFloatHash;
	int iResult = 0;

	if ( !exampleValueStringTake() || !exampleValueCurrency() || !exampleValueWide() ) {
		iResult = 1;
		goto cleanup;
	}
	for ( size_t i = 0; i < (sizeof(arrValues) / sizeof(arrValues[0])); i++ ) {
		if ( arrValues[i] == NULL ) {
			iResult = 1;
			goto cleanup;
		}
	}
	if (
		!xrtValueGetBool(pTrue, &bTrue) ||
		!xrtValueGetInt(arrValues[0], &iVersion) ||
		!xrtValueGetFloat(arrValues[1], &fVersion) ||
		!xrtValueGetString(arrValues[2], &Name) ||
		!xrtValueGetBytes(arrValues[3], &Data) ||
		!xrtValueGetTime(arrValues[4], &Time) ||
		!xrtValueGetPointer(arrValues[5], &pPointer) ||
		!xrtValueHash(arrValues[0], &iIntHash) ||
		!xrtValueHash(arrValues[1], &iFloatHash) ||
		!xrtValueScalarEqual(arrValues[0], arrValues[1]) ||
		!bTrue ||
		(iVersion != 2) ||
		(fVersion != 2.0) ||
		(Data.Size != 3) ||
		(Time != (xtime)1234567) ||
		(pPointer != &iMarker) ||
		(iIntHash != iFloatHash) ||
		(xrtValueType(arrValues[2]) != XVALUE_STRING) ||
		!xrtValueIs(arrValues[2], XVALUE_STRING) ||
		!xrtValueIsNumber(arrValues[0]) ||
		xrtValueIsContainer(arrValues[0]) ||
		!xrtValueTruthy(arrValues[2]) ||
		(xrtValueType(xrtValueNull()) != XVALUE_NULL)
	) {
		iResult = 2;
		goto cleanup;
	}

	printf("%.*s value API v%lld\n", (int)Name.Size, Name.Data, (long long)iVersion);
	printf("time type: %s\n", xrtValueTypeName(xrtValueType(arrValues[4])));

cleanup:
	for ( size_t i = 0; i < (sizeof(arrValues) / sizeof(arrValues[0])); i++ ) {
		xrtValueRelease(arrValues[i]);
	}
	xrtValueRelease(pTrue);
	xrtValueRelease(xrtValueNull());
	return iResult;
}
