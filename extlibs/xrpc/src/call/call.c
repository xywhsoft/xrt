#include <xrpc/call.h>
#include "../internal/xrpc_call_internal.h"
#include <xrt/atomic.h>
#include <xrt/memory.h>
#include <math.h>
#include <string.h>

#if defined(XRPC_FEATURE_XRPC_CALL)
struct xrpccall {
	xatomic32 References;
	xrpccallconfig Config;
	double Deadline;
	xpromise* Promise;
	xcancel* Cancel;
	xrpccallresult* Result;
	xrpcdelivery Delivery;
	bool ContextOwned, Destroying, Batch, QuotaOwned;
};
static bool xrpcCallReport(xerrkind Kind,xrpccallerror Code,cstr Message)
{xrtSetErrorInfo(Kind,"xrt.rpc",(int32)Code,Message);return false;}
static void xrpcCallResultDrop(ptr Value,ptr User)
{
	(void)User;xrpccallresult* R=Value;
	xrpcResponsesRelease(R->Responses);xrtErrorFree((xerror*)R->Cause);
#if defined(XRPC_FEATURE_XRPC_RESULT_QUOTA)
	if(User){xrpcResultQuotaFree(R);return;}
#endif
	xrtFree(R);
}
static void xrpcCallUnref(xrpccall* C)
{
	if(xrtAtomic32FetchSub(&C->References,1,XMEMORY_ACQ_REL)!=1)return;
	xrtCancelDestroy(C->Cancel);
	if(C->ContextOwned && C->Config.Drop)C->Config.Drop(C->Config.User);
	xrtFree(C);
}
static void xrpcCallWake(const void* User)
{const xrpccall* C=User;if(C->Config.Wake)C->Config.Wake(C->Config.User);}
static bool xrpcCallRefTry(const void* Value)
{
	xrpccall* C=(xrpccall*)Value;uint32 Count=xrtAtomic32Load(&C->References,XMEMORY_RELAXED);
	while(Count!=UINT32_MAX){if(xrtAtomic32CompareExchange(&C->References,&Count,Count+1u,XMEMORY_RELAXED,XMEMORY_RELAXED))return true;}
	return false;
}
static void xrpcCallProducerDrop(const void* Value){xrpcCallUnref((xrpccall*)Value);}
static bool xrpcCallCount(const void* Value,size_t* Count)
{if(!Value || !Count)return false;*Count=xrtAtomic32Load(&((const xrpccall*)Value)->References,XMEMORY_RELAXED);return true;}
static bool xrpcCallOpaque(const void* Value,xrtownershipvisitor Visit,ptr Context)
{
	/* This is a real native RC node, not a synthetic leaf. Its activation and
	 * arbitrary native context have no collector admission/closed trace policy.
	 * Refuse traversal rather than certify an incomplete ownership graph. */
	(void)Value;(void)Visit;(void)Context;return false;
}
static const xrtownershipops xrpcCallOps={xrpcCallCount,xrpcCallOpaque};
static const xfutureproducerownershipv1 xrpcCallProducer={sizeof(xfutureproducerownershipv1),xrpcCallProducerDrop};
static const xfutureproducercancellationv1 xrpcCallCancellation={sizeof(xfutureproducercancellationv1),xrpcCallRefTry,xrpcCallWake};
XRPC_API bool xrpcCallConfigInit(xrpccallconfig* Config)
{
	if(!Config || !xrtMemRangeValid(Config,sizeof(*Config)))return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid RPC call config output");
	*Config=(xrpccallconfig){sizeof(*Config),5000,NULL,NULL,NULL};return true;
}
static bool xrpcCallConstruct(const xrpccallconfig* Config,xrpccall** Call,xfuture** Future,double Began,bool Sample,size_t Count,xrpcresultquota* Quota,bool* Limited)
{
	(void)Quota;(void)Limited;
	if(!Call || !Future || !xrtMemRangeValid(Call,sizeof(*Call)) || !xrtMemRangeValid(Future,sizeof(*Future)) ||
		xrtMemRangesOverlap(Call,sizeof(*Call),Future,sizeof(*Future)) || (Config &&
		(!xrtMemRangeValid(Config,sizeof(*Config)) || xrtMemRangesOverlap(Call,sizeof(*Call),Config,sizeof(*Config)) ||
		 xrtMemRangesOverlap(Future,sizeof(*Future),Config,sizeof(*Config)))))
		return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid RPC call constructor spans/overlap");
	xrpccallconfig Limits;if(Config)Limits=*Config;else xrpcCallConfigInit(&Limits);
	if(Limits.Size!=sizeof(Limits) || (Limits.Timeout<0 && Limits.Timeout!=XRT_WAIT_FOREVER))
		return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid RPC call configuration");
	double Deadline=INFINITY;
	if(Limits.Timeout!=XRT_WAIT_FOREVER){
		if(Sample)Began=xrtTimer();
		if(!isfinite(Began)){
			/* Preserve the entry clock's diagnostic, including for entered callers. */
			if(!xrtGetError())xrpcCallReport(XERR_IO,XRPC_CALL_STATE,"RPC monotonic clock unavailable");
			return false;
		}
		Deadline=Limits.Timeout==0?Began:nextafter(Began+(double)(Limits.Timeout/1000)+(double)(Limits.Timeout%1000)*.001,INFINITY);
		if(!isfinite(Deadline))return xrpcCallReport(XERR_RANGE,XRPC_CALL_STATE,"RPC call deadline is not finite");
	}
	size_t ResultBytes=Count?sizeof(xrpcbatchcallresult)+Count*sizeof(size_t):sizeof(xrpccallresult);ptr Reserved=NULL;
#if defined(XRPC_FEATURE_XRPC_RESULT_QUOTA)
	if(Quota){Reserved=xrpcResultQuotaAlloc(Quota,ResultBytes,Limited);if(!Reserved)return false;}
#endif
	xrpccall* C=xrtMalloc(sizeof(*C));if(!C){
#if defined(XRPC_FEATURE_XRPC_RESULT_QUOTA)
		if(Reserved)xrpcResultQuotaFree(Reserved);
#endif
		return xrpcCallReport(XERR_MEMORY,XRPC_CALL_ALLOCATION,"RPC call allocation failed");}
	*C=(xrpccall){0};xrtAtomic32Init(&C->References,2);C->Config=Limits;
	C->Deadline=Deadline;
	C->Batch=Count!=0;C->QuotaOwned=Quota!=NULL;
	xfuture* Observer=NULL;C->Result=Reserved?Reserved:xrtMalloc(ResultBytes);
	if(!C->Result)xrpcCallReport(XERR_MEMORY,XRPC_CALL_ALLOCATION,"RPC call result allocation failed");
	if(C->Result){*C->Result=(xrpccallresult){0};
		if(Count){xrpcbatchcallresult* B=(xrpcbatchcallresult*)C->Result;B->Count=Count;B->Indices=(size_t*)(B+1);
			for(size_t K=0;K<Count;++K)((size_t*)B->Indices)[K]=SIZE_MAX;}
		C->Promise=xrtPromiseCreate(&Observer,NULL);}
	if(C->Promise)C->Cancel=xrtPromiseCancelToken(C->Promise);
	bool Bound=C->Cancel && xrtPromiseProducerBindTakeV2(C->Promise,(xrtownershipref){C,&xrpcCallOps},&xrpcCallProducer,&xrpcCallCancellation);
	if(!Bound){
		xerror* Error=xrtTakeError();xrtPromiseDestroy(C->Promise);xrtFutureDestroy(Observer);
#if defined(XRPC_FEATURE_XRPC_RESULT_QUOTA)
		if(C->QuotaOwned)xrpcResultQuotaFree(C->Result);else
#endif
		xrtFree(C->Result);
		xrtCancelDestroy(C->Cancel);xrtFree(C);
		xrtClearError();xrtSetErrorTake(Error);return false;
	}
	C->ContextOwned=true;*Call=C;*Future=Observer;return true;
}
bool xrpcCallCreateEntered(const xrpccallconfig* Config,xrpccall** Call,xfuture** Future,double Began)
{return xrpcCallConstruct(Config,Call,Future,Began,false,0,NULL,NULL);}
static bool xrpcBatchCallConstruct(const xrpccallconfig* Config,size_t Count,xrpccall** Call,xfuture** Future,double Began,bool Sample)
{
	if(!Count || Count>65536u || Count>(SIZE_MAX-sizeof(xrpcbatchcallresult))/sizeof(size_t))
		return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid RPC batch item count");
	return xrpcCallConstruct(Config,Call,Future,Began,Sample,Count,NULL,NULL);
}
bool xrpcBatchCallCreateEntered(const xrpccallconfig* Config,size_t Count,xrpccall** Call,xfuture** Future,double Began)
{return xrpcBatchCallConstruct(Config,Count,Call,Future,Began,false);}
#if defined(XRPC_FEATURE_XRPC_RESULT_QUOTA)
bool xrpcCallCreateQuota(const xrpccallconfig* Config,size_t Count,xrpccall** Call,xfuture** Future,double Began,xrpcresultquota* Quota,bool* Limited)
{
	*Limited=false;
	if(!Quota || Count>65536u || Count>(SIZE_MAX-sizeof(xrpcbatchcallresult))/sizeof(size_t))
		return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid quota RPC constructor");
	return xrpcCallConstruct(Config,Call,Future,Began,false,Count,Quota,Limited);
}
#endif
XRPC_API bool xrpcCallCreate(const xrpccallconfig* Config,xrpccall** Call,xfuture** Future)
{return xrpcCallConstruct(Config,Call,Future,0,true,0,NULL,NULL);}
XRPC_API bool xrpcBatchCallCreate(const xrpccallconfig* Config,size_t Count,xrpccall** Call,xfuture** Future)
{return xrpcBatchCallConstruct(Config,Count,Call,Future,0,true);}
XRPC_API bool xrpcCallMarkSent(xrpccall* Call)
{
	if(!Call)return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"RPC call is NULL");
	if(!Call->Promise)return false;
	Call->Delivery=XRPC_MAY_HAVE_EXECUTED;return true;
}
XRPC_API double xrpcCallDeadline(const xrpccall* Call)
{if(!Call){xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"RPC call is NULL");return NAN;}return Call->Deadline;}
XRPC_API bool xrpcCallCancellationRequested(const xrpccall* Call)
{if(!Call)return xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"RPC call is NULL");return xrtCancelRequested(Call->Cancel);}
/* A finite call cannot prove that time remains if its clock is unavailable.
 * Fail closed as TIMEOUT; this is not a Cause supplied by the transport. */
static bool xrpcCallDue(const xrpccall* C,double Now)
{return C->Deadline!=INFINITY && (!isfinite(Now) || Now>=C->Deadline);}
static double xrpcCallNow(const xrpccall* C)
{
	if(C->Deadline==INFINITY)return 0;
	xerror* Previous=xrtTakeError();double Now=xrtTimer();xerror* ClockError=NULL;
	if(xrtTrySwapErrorTake(Previous,&ClockError))xrtErrorFree(ClockError);
	else xrtSetErrorTake(Previous);
	return Now;
}
static xrpccallfinish xrpcCallPublish(xrpccall* C,xrpccallstatus Status,xrpcresponses* Responses,size_t Index,const xerror* Cause,bool Reply,const size_t* Indices,bool Due)
{
	if(Responses && !xrpcResponsesRetain(Responses))return XRPC_CALL_FINISH_ERROR;
	xerror* Held=Cause?xrtErrorRef(Cause):NULL;
	if(Cause && !Held){xrpcResponsesRelease(Responses);return XRPC_CALL_FINISH_ERROR;}
	if(!xrpcCallRefTry(C)){
		xrpcResponsesRelease(Responses);xrtErrorFree(Held);xrpcCallReport(XERR_RANGE,XRPC_CALL_STATE,"RPC call references overflow");return XRPC_CALL_FINISH_ERROR;}
	if(Due || xrpcCallDue(C,xrpcCallNow(C)))Status=XRPC_CALL_TIMEOUT;
	else if(xrtCancelRequested(C->Cancel))Status=XRPC_CALL_CANCELLED;
	if(Status!=XRPC_CALL_OK && Status!=XRPC_CALL_REMOTE_ERROR && Status!=XRPC_CALL_BATCH_DONE){xrpcResponsesRelease(Responses);Responses=NULL;Index=0;}
	xpromise* Promise=C->Promise;xrpccallresult* Result=C->Result;
	if(C->Batch){xrpcbatchcallresult* B=(xrpcbatchcallresult*)Result;Index=SIZE_MAX;
		if(Status==XRPC_CALL_BATCH_DONE)memcpy((size_t*)B->Indices,Indices,B->Count*sizeof(size_t));
		else for(size_t K=0;K<B->Count;++K)((size_t*)B->Indices)[K]=SIZE_MAX;}
	*Result=(xrpccallresult){Status,Reply?XRPC_REPLIED:C->Delivery,Responses,Index,Held};
	C->Promise=NULL;C->Result=NULL;
	xerror* Previous=xrtTakeError();bool Published=xrtPromiseResolveOwned(Promise,Result,xrpcCallResultDrop,C->QuotaOwned?Result:NULL);
	if(Published)xrtPromiseDestroy(Promise);
	else {C->Promise=Promise;C->Result=Result;xrpcResponsesRelease(Result->Responses);xrtErrorFree((xerror*)Result->Cause);*Result=(xrpccallresult){0};
		if(C->Batch){xrpcbatchcallresult* B=(xrpcbatchcallresult*)Result;for(size_t K=0;K<B->Count;++K)((size_t*)B->Indices)[K]=SIZE_MAX;}}
	if(Published){xrpcCallUnref(C);xrtClearError();xrtSetErrorTake(Previous);return XRPC_CALL_FINISHED;}
	xerror* Error=xrtTakeError();xrpcCallUnref(C);xrtErrorFree(Previous);xrtClearError();xrtSetErrorTake(Error);return XRPC_CALL_FINISH_ERROR;
}
XRPC_API xrpccallfinish xrpcCallFinish(xrpccall* C,xrpccallstatus Status,xrpcresponses* Responses,size_t Index,const xerror* Cause)
{
	if(!C){xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"RPC call is NULL");return XRPC_CALL_FINISH_ERROR;}
	if(!C->Promise)return XRPC_CALL_ALREADY_DONE;
	bool Reply=Status==XRPC_CALL_OK || Status==XRPC_CALL_REMOTE_ERROR;
	if(Status<XRPC_CALL_OK || Status>XRPC_CALL_HTTP_ERROR || Status==XRPC_CALL_BATCH_DONE || (C->Batch && Reply) ||
		(Status==XRPC_CALL_NOTIFY_DONE && C->Delivery==XRPC_NOT_SENT) || (Reply?!Responses:(Responses!=NULL || Index!=0)))goto Argument;
	if(Reply){xrpcresponseinfo Info={0};Info.Size=sizeof(Info);
		if(!xrpcResponsesInfo(Responses,&Info))return XRPC_CALL_FINISH_ERROR;
		if(Index>=Info.Count || Info.Messages[Index].Kind!=(Status==XRPC_CALL_OK?XRPC_MESSAGE_RESULT:XRPC_MESSAGE_ERROR))goto Argument;}
	return xrpcCallPublish(C,Status,Responses,Index,Cause,Reply,NULL,false);
Argument:
	xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid RPC call terminal status/response/index");return XRPC_CALL_FINISH_ERROR;
}
XRPC_API xrpccallfinish xrpcBatchCallFinish(xrpccall* C,xrpcresponses* Responses,const size_t* Indices,size_t Count,const xerror* Cause)
{
	if(!C){xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"RPC call is NULL");return XRPC_CALL_FINISH_ERROR;}
	if(!C->Promise)return XRPC_CALL_ALREADY_DONE;
	if(!C->Batch || !Responses || !Indices)goto Argument;
	xrpcbatchcallresult* B=(xrpcbatchcallresult*)C->Result;
	if(Count!=B->Count || !xrtMemRangeValid(Indices,Count*sizeof(*Indices)) ||
		xrtMemRangesOverlap(Indices,Count*sizeof(*Indices),C,sizeof(*C)) ||
		xrtMemRangesOverlap(Indices,Count*sizeof(*Indices),B,sizeof(*B)+Count*sizeof(size_t)))goto Argument;
	xrpcresponseinfo I={0};I.Size=sizeof(I);if(!xrpcResponsesInfo(Responses,&I))return XRPC_CALL_FINISH_ERROR;
	if(!I.Batch || I.Count>Count)goto Argument;
	unsigned char* Seen=(unsigned char*)B->Indices;memset(Seen,0,(I.Count+7u)/8u);size_t Matched=0;
	for(size_t K=0;K<Count;++K){size_t V=Indices[K];if(V==SIZE_MAX)continue;
		if(V>=I.Count || (Seen[V/8u]&(1u<<(V%8u))))goto Argument;
		Seen[V/8u]|=(unsigned char)(1u<<(V%8u));++Matched;}
	if(Matched!=I.Count)goto Argument;
	return xrpcCallPublish(C,XRPC_CALL_BATCH_DONE,Responses,SIZE_MAX,Cause,true,Indices,false);
Argument:
	xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"invalid RPC batch completion/map");return XRPC_CALL_FINISH_ERROR;
}
static xrpccallfinish xrpcCallPollStopped(xrpccall* C,double Now,bool Replied)
{
	if(!C){xrpcCallReport(XERR_ARGUMENT,XRPC_CALL_ARGUMENT,"RPC call is NULL");return XRPC_CALL_FINISH_ERROR;}
	if(!C->Promise)return XRPC_CALL_ALREADY_DONE;
	if(xrpcCallDue(C,Now))return xrpcCallPublish(C,XRPC_CALL_TIMEOUT,NULL,0,NULL,Replied,NULL,true);
	if(xrtCancelRequested(C->Cancel))return xrpcCallPublish(C,XRPC_CALL_CANCELLED,NULL,0,NULL,Replied,NULL,false);
	return XRPC_CALL_PENDING;
}
xrpccallfinish xrpcCallPollAt(xrpccall* C,double Now)
{return xrpcCallPollStopped(C,Now,false);}
#if defined(XRPC_FEATURE_XRPC_DUPLEX)
xrpccallfinish xrpcCallPollReplied(xrpccall* C)
{return xrpcCallPollStopped(C,C && C->Promise?xrpcCallNow(C):0,true);}
#endif
XRPC_API xrpccallfinish xrpcCallPoll(xrpccall* C)
{
	return xrpcCallPollAt(C,C && C->Promise?xrpcCallNow(C):0);
}
XRPC_API bool xrpcCallDestroy(xrpccall* C)
{
	if(!C || C->Destroying)return true;
	xerror* Previous=xrtTakeError();
	C->Destroying=true;
	if(C->Promise && xrpcCallFinish(C,XRPC_CALL_CLOSED,NULL,0,NULL)==XRPC_CALL_FINISH_ERROR){
		C->Destroying=false;xerror* Error=xrtTakeError();xrtErrorFree(Previous);xrtClearError();xrtSetErrorTake(Error);return false;}
	xrpcCallUnref(C);xrtClearError();xrtSetErrorTake(Previous);return true;
}
#endif
