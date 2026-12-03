#define XREDIS_MODULE_XREDIS_CLIENT
#define XRT_MODULE_MEMORY_STATS
#include <xredis/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
#include "../support/admission_clock.h"
#define XREDIS_IMPLEMENTATION
#include "../../../../single/extlibs/xredis.h"
#undef xrtTimer
#define main testClientSuite
#include "../test_client.c"
#undef main

enum { TEST_DRAIN_BYTES = 64 };

typedef struct testdrain {
	xredisclient* Client;
	xatomic32 Held;
} testdrain;

static void testDrainHoldWrite(xnetworker* Worker, ptr Data)
{
	(void)Worker;
	testdrain* Test = Data;
	xnetstream* Stream = Test->Client->Stream;
	testRequire(!Stream->WriteConsuming && !Stream->WritePending && xrtNetStreamPending(Stream) == 0,
		"test starts with an idle transport");
	/* Hold the owner's write drive until both requests reach the transport
	 * budget. Native socket buffers can accept the first write immediately. */
	Stream->WriteConsuming = true;
	xrtAtomic32Store(&Test->Held, 1, XMEMORY_RELEASE);
}

static void testDrainReleaseWrite(xnetworker* Worker, ptr Data)
{
	(void)Worker;
	xredisclient* Client = Data;
	xnetstream* Stream = Client->Stream;
	testRequire(Stream->WriteConsuming && Client->SentCount == 1 && Client->PendingHead != NULL &&
		xrtNetStreamPending(Stream) == Client->SentHead->WireBytes &&
		xrtNetStreamWritable(Stream) < Client->PendingHead->WireBytes,
		"second request must wait for transport credit");
	Stream->WriteConsuming = false;
	__xrtNetStreamDriveWrite(Stream);
}

static bool testDrainCommand(redispeer* Peer, xredisreply* Reply, ptr Data)
{
	(void)Data;
	xredisreplyvalue Root, Command, Value;
	testRequire(xredisReplyGet(Reply, 0, &Root) && Root.ChildCount == 2 &&
		xredisReplyGet(Reply, Root.FirstChild, &Command) && xredisReplyGet(Reply, Command.Next, &Value) &&
		Value.Data.Size == TEST_DRAIN_BYTES, "pressured request envelope");
	if (xrtAtomic32Load(&Peer->Commands, XMEMORY_RELAXED) == 0) {
		testRequire(redisPeerName(Command, "FIRST"), "first pressured request");
	} else {
		testRequire(redisPeerName(Command, "SECOND"), "second pressured request");
		redisPeerSend(Peer, ":1\r\n:2\r\n", 8);
	}
	return true;
}

static void testClientDrainReturnsCredit(void)
{
	redispeer Peer; redisPeerStart(&Peer);
	redispeerhook Hook = {testDrainCommand, NULL};
	xrtAtomicPtrStore(&Peer.Hook, &Hook, XMEMORY_RELEASE);
	xredisclientconfig Config; xredisClientConfigInit(&Config);
	Config.Stream.WriteLimit = Config.Stream.WriteHighWater = TEST_DRAIN_BYTES + 64;
	Config.Stream.WriteLowWater = 0;
	Config.MaxCommandBytes = Config.Stream.WriteLimit;
	Config.MaxInFlight = 2;
	xredisclient* Client = testClientConnect(&Peer, &Config);
	xfuture* Ready = xredisClientReady(Client);
	testRequire(Ready && xrtFutureWaitFor(Ready, 5000) == XWAIT_OK, "pressured client readiness");
	const xredisreadyresult* Outcome = xrtFutureValue(Ready);
	testRequire(Outcome && Outcome->Status == XREDIS_READY_OK, "pressured client open");
	xrtFutureDestroy(Ready); redisPeerWait(&Peer.Accepted, 1);

	testdrain Test = {.Client = Client};
	xrtAtomic32Init(&Test.Held, 0);
	testRequire(xrtNetEnginePost(Peer.Engine, 0, testDrainHoldWrite, &Test), "hold transport write drive");
	redisPeerWait(&Test.Held, 1);

	static const unsigned char Payload[TEST_DRAIN_BYTES] = {0};
	xbytesview Args[] = {XRT_BYTES_LITERAL("FIRST"), {Payload, sizeof(Payload)}};
	xfuture* First = NULL; xfuture* Second = NULL;
	testRequire(xredisClientCallAsync(Client, Args, 2, XRT_WAIT_FOREVER, &First) == XREDIS_ADMISSION_ACCEPTED,
		"first pressured admission");
	Args[0] = (xbytesview)XRT_BYTES_LITERAL("SECOND");
	testRequire(xredisClientCallAsync(Client, Args, 2, XRT_WAIT_FOREVER, &Second) == XREDIS_ADMISSION_ACCEPTED,
		"second pressured admission");
	xnetpost Barrier;
	testRequire(xrtNetPostInit(&Barrier) && xrtNetPost(Client->Worker, &Barrier, testDrainReleaseWrite, Client),
		"release on the same worker queue after client submission");

	/* The peer withholds both replies until the second command arrives, so
	 * reply credit cannot be the event that releases the pending write. */
	const xredisrequestresult* A = testClientResult(First);
	const xredisrequestresult* B = testClientResult(Second);
	xredisreplyvalue Value;
	testRequire(A->Status == XREDIS_REQUEST_OK && A->Delivery == XREDIS_REPLIED &&
		xredisReplyGet(A->Reply, 0, &Value) && Value.Integer == 1 &&
		B->Status == XREDIS_REQUEST_OK && B->Delivery == XREDIS_REPLIED &&
		xredisReplyGet(B->Reply, 0, &Value) && Value.Integer == 2, "transport drain did not return write credit in order");
	xrtFutureDestroy(First); xrtFutureDestroy(Second); testClientClose(&Peer, Client);
}

#if defined(__linux__) && defined(XRT_FEATURE_NET_PORT_EPOLL)
static void testBatchReleaseWrite(xnetworker* Worker, ptr Data)
{
	(void)Worker;
	xredisclient* Client = Data;
	xnetstream* Stream = Client->Stream;
	testRequire(Client->BatchTcp && Stream->WriteConsuming && Client->SentCount == 4 && Client->PendingHead != NULL &&
		Client->PendingHead->Previous == NULL &&
		Stream->WriteBuffer.Head != NULL && Stream->WriteBuffer.Head->Release == __xrtNetStreamRefsRelease &&
		xrtNetStreamWritable(Stream) < Client->PendingHead->WireBytes,
		"first batch accepted and second batch restored behind the write limit");
	Stream->WriteConsuming = false;
	__xrtNetStreamDriveWrite(Stream);
}

static void testClientBatchDrainReturnsCredit(void)
{
	redispeer Peer; redisPeerStart(&Peer); xredisclientconfig Config; xredisClientConfigInit(&Config);
	Config.MaxCommandBytes = Config.Stream.WriteLimit = Config.Stream.WriteHighWater = 96;
	Config.Stream.WriteLowWater = 0;
	xredisclient* Client = testClientConnect(&Peer, &Config);
	xfuture* Warm = testClientSubmit(Client, "PING", NULL, 5000);
	testRequire(testClientResult(Warm)->Status == XREDIS_REQUEST_OK, "batch drain warmup"); xrtFutureDestroy(Warm);
	xnetworker* Worker = xrtNetEngineWorker(Peer.Engine, 0);
	testdrain Drain = {.Client = Client};
	testRequire(xrtNetEnginePost(Peer.Engine, 0, testDrainHoldWrite, &Drain), "hold transport for two batches");
	redisPeerWait(&Drain.Held, 1);
	testClientStall Stall = {0};
	testRequire(xrtNetEnginePost(Peer.Engine, 0, testClientStallWorker, &Stall), "hold owner while submitting both batches");
	redisPeerWait(&Stall.Entered, 1);
	xfuture* Futures[8];
	for (size_t Index = 0; Index < 8; ++Index) {
		char Text[16]; snprintf(Text, sizeof(Text), "%zu", Index + 100);
		Futures[Index] = testClientSubmit(Client, "ID", Text, XRT_WAIT_FOREVER);
	}
	xnetpost Barrier;
	testRequire(xrtNetPostInit(&Barrier) && xrtNetPost(Worker, &Barrier, testBatchReleaseWrite, Client),
		"inspect and drain after the batch submission turn");
	xrtAtomic32Store(&Stall.Release, 1, XMEMORY_RELEASE);
	for (size_t Index = 0; Index < 8; ++Index) {
		const xredisrequestresult* Result = testClientResult(Futures[Index]); xredisreplyvalue Value;
		testRequire(Result->Status == XREDIS_REQUEST_OK && Result->Delivery == XREDIS_REPLIED &&
			xredisReplyGet(Result->Reply, 0, &Value) && Value.Integer == (int64)Index + 100,
			"restored batch sent once in FIFO order");
		xrtFutureDestroy(Futures[Index]);
	}
	testClientClose(&Peer, Client);
}
#endif

static void testClientAdmissionClock(void)
{
	redispeer Peer;
	redisPeerStart(&Peer);
	xredisclient* Client = testClientConnect(&Peer, NULL);
	xbytesview Ping = XRT_BYTES_LITERAL("PING");
	const int64 Timeouts[] = {0, 5000};
	for (size_t I = 0; I < sizeof(Timeouts) / sizeof(Timeouts[0]); ++I) {
		xfuture* Output = (xfuture*)(uintptr_t)1;
		FailAdmissionClock = true;
		testRequire(xredisClientCallAsync(Client, &Ping, 1, Timeouts[I], &Output) == XREDIS_ADMISSION_ERROR &&
			Output == (xfuture*)(uintptr_t)1 && !FailAdmissionClock && xrtErrorKind(xrtGetError()) == XERR_IO,
			"finite call refuses unavailable entry clock with original I/O error");
		xrtClearError();
	}
	testRequire(!xrtAtomic32Load(&Peer.Commands, XMEMORY_ACQUIRE), "clock refusal sent a command");
	FailAdmissionClock = true;
	xfuture* Recovery = testClientSubmit(Client, "PING", NULL, XRT_WAIT_FOREVER);
	testRequire(!FailAdmissionClock && testClientResult(Recovery)->Status == XREDIS_REQUEST_OK,
		"infinite call still succeeds without an entry clock");
	xrtClearError();
	redisPeerWait(&Peer.Commands, 1);
	testRequire(xrtAtomic32Load(&Peer.Commands, XMEMORY_ACQUIRE) == 1, "only the recovery call reaches Redis");
	xrtFutureDestroy(Recovery);
	testClientClose(&Peer, Client);
}

int main(void)
{
	testClientAdmissionClock();
	testClientDrainReturnsCredit();
#if defined(__linux__) && defined(XRT_FEATURE_NET_PORT_EPOLL)
	testClientBatchDrainReturnsCredit();
#endif
	return testClientSuite();
}
