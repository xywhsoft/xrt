#ifndef XRT_INTERNAL_CANCEL_H
#define XRT_INTERNAL_CANCEL_H
#include "xrt_internal.h"
#if defined(XRT_FEATURE_CANCEL)
/* 调用方须已持有所有权变更作用域，返回的令牌仍须正常释放。 */
xcancel* __xrtCancelRefInScope(xcancel* pCancel);
xcancel* __xrtCancelChildInScope(xcancel* pParent);

#if defined(XRT_FEATURE_TASK_POOL)
uint64 __xrtCancelQueueStamp(void);
bool __xrtCancelQueueCheck(xcancel* pCancel);
#endif
/* Collector-only: the same exclusive freeze has admitted this observer-free
 * token. Publish last-producer cancellation without locks, allocation or user
 * notification. Never use this for an ordinary cancellation request. */
void __xrtCancelOwnershipCloseUnobserved(xcancel* pCancel);
#endif
#endif
