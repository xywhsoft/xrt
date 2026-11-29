#define XMQTT_MODULE_XMQTT_SERVER_STORE
#include <xmqtt/features.h>
#if defined(XRT_FEATURE_FILE) || defined(XMQTT_FEATURE_XMQTT_CLIENT)
#error "the broker store must select only its required protocol closure"
#endif
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
static bool checkpointCancelTimer(xnetengine* Engine, uint64 Id);
#define xrtNetEngineTimerCancelCurrent checkpointCancelTimer
#define XMQTT_IMPLEMENTATION
#include "../../../../single/extlibs/xmqtt.h"
#undef xrtNetEngineTimerCancelCurrent
#define main testStoreMain
#include "../test_server_store.c"
#undef main

static xmqttserverpeer* ClosingPeer;

static bool checkpointCancelTimer(xnetengine* Engine, uint64 Id)
{
	if (Engine) return xrtNetEngineTimerCancelCurrent(Engine, Id);
	testRequire(Id == 1 && ClosingPeer && ClosingPeer->Closing &&
		xrtAtomic32Load(&ClosingPeer->Session->State, XMEMORY_ACQUIRE) == XMQTT_SERVER_ONLINE &&
		!xrtAtomic32Load(&ClosingPeer->OutgoingStopped, XMEMORY_RELAXED),
		"persistent routing stays available until the close changes session state");
	ClosingPeer = NULL;
	return true;
}

int main(void)
{
	xmqttserver Server = {0};
	xmqttserversession Session = {.Server = &Server, .Persistent = true};
	xmqttserverpeer Peer = {.Server = &Server, .Session = &Session, .Timer = 1, .Online = true};
	Session.Peer = &Peer;
	testRequire(xrtMutexInit(&Session.Gate), "initialize persistent session gate");
	xrtAtomic32Init(&Session.State, XMQTT_SERVER_ONLINE);
	xrtAtomic32Init(&Peer.TakenOver, 0);
	xrtAtomic32Init(&Peer.OutgoingStopped, 0);
	xrtAtomic32Init(&Peer.SessionExpiry, 60);
	ClosingPeer = &Peer;
	xmqttServerPeerClosed(&Peer);
	testRequire(!ClosingPeer && xrtAtomic32Load(&Session.State, XMEMORY_ACQUIRE) == XMQTT_SERVER_OFFLINE &&
		xrtAtomic32Load(&Peer.OutgoingStopped, XMEMORY_RELAXED) && Session.Expires > Peer.ClosedAt,
		"transport close stops output as the persistent session becomes offline");
	xrtMutexUnit(&Session.Gate);
	return testStoreMain();
}
