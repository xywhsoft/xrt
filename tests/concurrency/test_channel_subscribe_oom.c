#include "../test.h"

static int testNotified,testDropped;

#if !defined(XRT_FEATURE_MEMORY_DEBUG)
static size_t testCalls,testFail,testLive;
static ptr testAlloc(ptr pContext,size_t iSize)
{
	ptr pMemory;
	(void)pContext;
	if(++testCalls==testFail) return NULL;
	pMemory=malloc(iSize);
	if(pMemory) testLive++;
	return pMemory;
}
static ptr testRealloc(ptr pContext,ptr pMemory,size_t iSize)
{
	(void)pContext;
	if(++testCalls==testFail) return NULL;
	if(!pMemory) return testAlloc(NULL,iSize);
	return realloc(pMemory,iSize);
}
static void testFree(ptr pContext,ptr pMemory)
{
	(void)pContext;
	if(pMemory) { testRequire(testLive>0u,"allocator credit underflow"); testLive--; free(pMemory); }
}
#endif
static void testNotify(xchannelsubscription* pSubscription,ptr pData)
{ (void)pSubscription; (void)pData; testNotified++; }
static void testDrop(const void* pData) { (void)pData; testDropped++; }
static const xchannelsubscribepolicyv1 testPolicy={sizeof(xchannelsubscribepolicyv1),testNotify,testDrop};

int main(void)
{
	#if !defined(XRT_FEATURE_MEMORY_DEBUG)
	xallocator tAllocator={NULL,testAlloc,testRealloc,testFree};
	xchannel tChannel;
	enum { CaseCount = 65 };
	xchannelsubscribecase tCases[CaseCount];
	size_t iBaseline;
	testRequire(xrtSetAllocator(&tAllocator),"OOM allocator installation failed");
	testRequire(xrtChannelInit(&tChannel,0u),"OOM channel init failed");
	/* 大型订阅越过小块缓存，整个 Create 只需分配一次。 */
	for(size_t i=0;i<CaseCount;i++)
		tCases[i]=(xchannelsubscribecase){&tChannel,XCHANNEL_OP_RECV,NULL};
	xrtClearError();
	iBaseline=testLive;
	{
		xchannelsubscription* pSubscription;
		testCalls=0; testFail=1;
		pSubscription=xrtChannelSubscribeCreateV1(tCases,CaseCount,NULL,&testPolicy);
		testRequire(!pSubscription && testCalls==1,"backing allocation failure missed Create");
		testRequire(!testNotified && !testDropped,"OOM consumed Data or notified");
		testFail=0;
		xrtClearError();
		testRequire(testLive==iBaseline,"Create failure retained storage");
	}
	{
		testCalls=0; testFail=2;
		xchannelsubscription* pSubscription=xrtChannelSubscribeCreateV1(tCases,CaseCount,NULL,&testPolicy);
		testRequire(pSubscription && testCalls==1,"Create allocated temporary case storage");
		testCalls=0; testFail=1;
		testRequire(xrtChannelSubscribeStart(pSubscription),"Start allocated after successful Create");
		testRequire(xrtChannelTrySend(&tChannel,NULL)==XCHANNEL_OK,"wake allocated after successful Create");
		xrtChannelSubscribeDestroy(pSubscription);
		testRequire(testCalls==0u && testNotified==1 && testDropped==1,"completion/cleanup allocated or lost Data");
	}
	testFail=0;
	xrtClearError();
	testRequire(xrtChannelUnit(&tChannel),"OOM unit found residual waiter");
	testRequire(testLive==iBaseline,"successful subscription retained storage");
	#else
		xchannel tChannel;
		xchannelsubscribecase tCases[1];
		testRequire(xrtMemDebugEnable(true),"logical OOM debug enable failed");
		testRequire(xrtChannelInit(&tChannel,0u),"logical OOM channel init failed");
		tCases[0]=(xchannelsubscribecase){&tChannel,XCHANNEL_OP_RECV,NULL};
		/* 小订阅即使命中缓存，也要覆盖唯一一次逻辑分配的失败与成功。 */
		xmemdebugsnapshot tBefore,tAfter;
		xrtMemDebugSnapshot(&tBefore);
		{
			xchannelsubscription* pSubscription;
			testRequire(xrtMemDebugFailAfter(0u),"logical OOM injection failed");
			pSubscription=xrtChannelSubscribeCreateV1(tCases,1u,NULL,&testPolicy);
			testRequire(!pSubscription && xrtMemDebugFailTriggered(),"logical OOM site not reached");
			xrtMemDebugFailClear();
			xrtClearError();
			xrtMemDebugSnapshot(&tAfter);
			testRequire(tAfter.LiveCount==tBefore.LiveCount && tAfter.LiveBytes==tBefore.LiveBytes &&
				!testNotified && !testDropped,"logical OOM rollback lost ownership");
		}
		{
			testRequire(xrtMemDebugFailAfter(1u),"logical allocation limit failed");
			xchannelsubscription* pSubscription=xrtChannelSubscribeCreateV1(tCases,1u,NULL,&testPolicy);
			xmemdebugsnapshot tCreated,tFinished;
			testRequire(pSubscription!=NULL,"logical OOM success setup failed");
			xrtMemDebugSnapshot(&tCreated);
			testRequire(xrtChannelSubscribeStart(pSubscription) &&
				xrtChannelTrySend(&tChannel,NULL)==XCHANNEL_OK,"logical OOM wake failed");
			xrtChannelSubscribeDestroy(pSubscription);
			testRequire(!xrtMemDebugFailTriggered() && tCreated.AllocCount==tBefore.AllocCount+1u,
				"subscription lifecycle exceeded one logical allocation");
			xrtMemDebugFailClear();
			xrtMemDebugSnapshot(&tFinished);
			testRequire(tCreated.AllocCount==tFinished.AllocCount &&
				testNotified==1 && testDropped==1,"logical allocation-free completion failed");
		}
		testRequire(xrtChannelUnit(&tChannel),"logical OOM residual waiter");
		xrtMemDebugSnapshot(&tAfter);
		testRequire(tAfter.LiveCount==tBefore.LiveCount && tAfter.LiveBytes==tBefore.LiveBytes,
			"logical OOM acceptance retained storage");
		testMemoryDebugDrain("logical OOM quarantine drain failed");
	#endif
	printf("[PASS] channel subscription complete Create allocation prefix; zero-allocation wait/wake/cleanup\n");
	return 0;
}
