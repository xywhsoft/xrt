#include "../test.h"



/* 按申请字节数注入失败，避免线程键和线程状态共用小块尺寸类时漏测。 */
static void rejectSet(xthreadkey* pKey, size_t iLimit, size_t iPeak)
{
	xallocationbudget* pBudget = NULL;
	xallocationbudgetinfo Info = {0};
	xallocationscope Scope = {0};
	int iValue = 7;

	Info.Size = sizeof(Info);
	testRequire(xrtAllocationBudgetCreate(iLimit, &pBudget), "thread key budget create");
	testRequire(xrtAllocationBudgetEnter(pBudget, &Scope), "thread key budget enter");
	testRequire(!xrtThreadKeySet(pKey, &iValue), "thread key set succeeded under OOM");
	testRequire(xrtErrorKind(xrtGetError()) == XERR_MEMORY, "thread key OOM error mismatch");
	xrtClearError();
	testRequire(xrtAllocationBudgetLeave(&Scope), "thread key budget leave");
	testRequire(xrtThreadKeyGet(pKey) == NULL, "failed thread key slot remained installed");
	testRequire(xrtAllocationBudgetInfo(pBudget, &Info) && Info.Rejections == 1 &&
		Info.PeakBytes == iPeak && !Info.LiveBytes && !Info.LiveCount, "thread key rollback");
	xrtAllocationBudgetFree(pBudget);
}



/* 线程状态只含一个链表头。分别拒绝状态分配和随后的值槽分配。 */
int main(void)
{
	xthreadkey* pKey = xrtThreadKeyCreate(NULL);
	int iValue = 7;

	testRequire(pKey != NULL, "thread key create failed");
	rejectSet(pKey, sizeof(ptr) - 1, 0);
	rejectSet(pKey, sizeof(ptr), sizeof(ptr));

	/* 解除故障后必须可以正常设置并取走同一个值。 */
	testRequire(xrtThreadKeySet(pKey, &iValue), "thread key recovery after OOM failed");
	testRequire(xrtThreadKeyGet(pKey) == &iValue, "thread key recovery value mismatch");
	testRequire(xrtThreadKeyTake(pKey) == &iValue, "thread key take after OOM failed");
	testRequire(xrtThreadKeyDestroy(pKey), "thread key destroy failed after slot OOM");

	printf("[PASS] thread key OOM\n");
	return 0;
}
