#include <stdio.h>
#include <xrt.h>



/*
 * 范例 concurrency/channel_select_cancel
 * 使用 XRT_MODULE_CHANNEL_SELECT_CANCEL 和预先取消的令牌。
 * 空通道无法立即接收。即使传入 XRT_WAIT_FOREVER，Select 仍会返回 XWAIT_CANCELLED。
 */


/* 用取消令牌中止一个尚未就绪的 Channel Select。 */
int main(void)
{
	xchannel Channel;
	xchannelcase Case;
	xchannelselectresult Result;
	xcancel* pCancel;
	ptr pValue = NULL;
	int iResult = 1;

	if ( !xrtChannelInit(&Channel, 0) ) {
		return 1;
	}
	pCancel = xrtCancelCreate();
	if ( (pCancel != NULL) && xrtCancelRequest(pCancel) ) {
		Case = xrtChannelCaseRecv(&Channel, &pValue);
		Result = xrtChannelSelectForCancel(
			&Case,
			1u,
			XRT_WAIT_FOREVER,
			pCancel
		);
		printf("select wait result: %d\n", (int)Result.Wait);
		iResult = (Result.Wait == XWAIT_CANCELLED) ? 0 : 2;
	}
	xrtCancelDestroy(pCancel);
	if ( !xrtChannelUnit(&Channel) && (iResult == 0) ) {
		iResult = 3;
	}
	return iResult;
}
