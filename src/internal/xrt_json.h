#ifndef XRT_INTERNAL_JSON_H
#define XRT_INTERNAL_JSON_H

#include "xrt_text_value.h"



#if defined(XRT_FEATURE_JSON_CORE)

/* 设置 JSON 模块错误；位置为空时不写入文本定位数据。 */
void __xrtJsonError(
	xerrkind Kind,
	xjsonerror Code,
	cstr sOperation,
	cstr sMessage,
	const xjsonlocation* pLocation
);

#endif



#if defined(XRT_FEATURE_JSON_SCAN)

/* 验证读取配置已初始化且字段值完整有效。 */
bool __xrtJsonReadConfigValid(const xjsonreadconfig* pConfig);
#endif

#if defined(XRT_FEATURE_JSONL_SCAN)
/* pConfig 已验证或由默认初始化生成；可共享跨记录预算。 */
bool __xrtJsonValidateBudget(
	xstrview Text, const xjsonreadconfig* pConfig, xtextvaluebudget* pBudget
);
#endif

#if defined(XRT_FEATURE_JSON_READ)
/* 逐行读取共享 DOM 构造与跨记录预算。 */
xvalue* __xrtJsonReadBudget(
	xstrview Text,
	const xjsonreadconfig* pConfig,
	xtextvaluebudget* pBudget
);

#endif

#if defined(XRT_FEATURE_JSON_WRITE)
bool __xrtJsonWriteConfigValid(const xjsonwriteconfig* pConfig);
#endif

#endif
