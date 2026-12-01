#include <inttypes.h>
#include <xredis/tracking.h>
#define main rrRouteMatrix
#include "redis_cluster_route.c"
#undef main

static void stopConnect(rrnode* Node, xnetengine* Engine, uint16 Port, xredisinitmode Mode)
{
    xredisClientInitConfigInit(&Node->Init);
    Node->Init.Mode = Mode;
    rrRequire(xrtNetAddrParse(&Node->Address, "127.0.0.1", Port) &&
        rrConnect(Engine, 0, 1, 10000, Node, &Node->Client), "open fixed ASK stop member");
    xfuture* Ready = xredisClientReady(Node->Client);
    const xredisreadyresult* Result = rrWait(Ready);
    rrRequire(Result->Status == XREDIS_READY_OK, "fixed member initialized");
    xrtFutureDestroy(Ready);
    rrRequire(xredisSharedPoolCreate(Engine, 1, &Node->Client, 1, NULL, &Node->Pool) ==
        XREDIS_ADMISSION_ACCEPTED, "claim fixed ASK stop pool");
}

static void stopClose(rrnode* Node)
{
    xfuture* Closed = xredisPoolClosed(Node->Pool);
    xredisPoolClose(Node->Pool);
    rrRequire(xrtFutureWaitFor(Closed, 10000) == XWAIT_OK, "physical pool retirement");
    xrtFutureDestroy(Closed);
    xredispoolinfo Info = {.Size = sizeof(Info)};
    rrRequire(xredisPoolInfo(Node->Pool, &Info) && !Info.Requests && !Info.CommandBytes &&
        !Info.Pending && !Info.Leased, "physical pool credits returned");
    xredisPoolRelease(Node->Pool);
    xredisClientRelease(Node->Client);
    rrDrop(Node);
}

static void stopVerifyPeer(rrnode* Node, cstr RunId)
{
    const xbytesview Info[] = {XRT_BYTES_LITERAL("INFO"), XRT_BYTES_LITERAL("SERVER")};
    xfuture* F = rrCall(Node->Pool, Info, 2);
    const xredisrequestresult* R = rrWait(F);
    rrRequire(R->Status == XREDIS_REQUEST_OK && rrContains(rrValue(R->Reply).Data, RunId),
        "owned test node before BLPOP or data mutation");
    xrtFutureDestroy(F);
}

static int64 stopClientId(xredispool* Pool)
{
    const xbytesview Id[] = {XRT_BYTES_LITERAL("CLIENT"), XRT_BYTES_LITERAL("ID")};
    xfuture* F = rrCall(Pool, Id, 2);
    const xredisrequestresult* R = rrWait(F);
    xredisreplyvalue V = rrValue(R->Reply);
    rrRequire(R->Status == XREDIS_REQUEST_OK && V.Type == XREDIS_REPLY_INTEGER && V.Integer > 0,
        "pool member identity");
    xrtFutureDestroy(F);
    return V.Integer;
}

static bool stopIsBlocked(xredispool* Control, int64 Id)
{
    char Text[32];
    int Length = snprintf(Text, sizeof(Text), "%" PRIi64, Id);
    rrRequire(Length > 0 && (size_t)Length < sizeof(Text), "format member identity");
    const xbytesview List[] = {XRT_BYTES_LITERAL("CLIENT"), XRT_BYTES_LITERAL("LIST"),
        XRT_BYTES_LITERAL("ID"), {(cbytes)Text, (size_t)Length}};
    xfuture* F = rrCall(Control, List, 4);
    const xredisrequestresult* R = rrWait(F);
    rrRequire(R->Status == XREDIS_REQUEST_OK, "inspect isolated target client");
    xbytesview Row = rrValue(R->Reply).Data;
    bool Blocked = rrContains(Row, " flags=b") && rrContains(Row, " cmd=blpop ");
    xrtFutureDestroy(F);
    return Blocked;
}

static xfuture* stopAsk(xredispool* Pool, const xbytesview* Args, size_t Count)
{
    xfuture* F = NULL;
    rrRequire(xredisSharedPoolAskingCall(Pool, Args, Count, 10000, &F) ==
        XREDIS_ADMISSION_ACCEPTED, "isolated importing-slot control");
    const xredisaskingresult* R = rrWait(F);
    rrRequire(R->ControlReceived && R->Control.Status == XREDIS_REQUEST_OK &&
        R->Query.Status == XREDIS_REQUEST_OK, "control ASKING and query succeeded");
    return F;
}

static void stopCheckResult(const xredisaskingresult* R, bool Cancel)
{
    rrRequire(R->ControlReceived && R->Control.Status == XREDIS_REQUEST_OK &&
        R->Control.Delivery == XREDIS_REPLIED && R->Control.Reply &&
        R->Query.Status == (Cancel ? XREDIS_REQUEST_CANCELLED : XREDIS_REQUEST_TIMEOUT) &&
        R->Query.Delivery == XREDIS_MAY_HAVE_EXECUTED && !R->Query.Reply,
        "stopped result preserves the known ASKING reply and uncertain query");
}

static xfuture* stopOne(rrcontext* Context, xredispool* Control, const xredisclustertopology* T,
    uint16 Slot, xbytesview Key, bool Stale, bool Cancel)
{
    rrnode* Target = &Context->Nodes[1];
    int64 Member = stopClientId(Target->Pool);
    xredistrackinginfo Tracking = {.Size = sizeof(Tracking)};
    rrRequire(xredisClientTrackingInfo(Target->Client, &Tracking), "initial reply cursor");
    uint64 Sequence = Tracking.Sequence;
    xredisclientinfo Before = {.Size = sizeof(Before)};
    rrRequire(xredisClientInfo(Target->Client, &Before), "initial native counters");

    const xbytesview Pop[] = {XRT_BYTES_LITERAL("BLPOP"), Key, XRT_BYTES_LITERAL("0")};
    xredisclusterrouteconfig C;
    xredisClusterRouteConfigInit(&C);
    C.GetPool = rrPool; C.Data = Context; C.Timeout = Cancel ? 10000 : 2000;
    xredisclusterroute* Route = NULL;
    rrRequire(xredisClusterRouteCreate(T, (xbytesview)XRT_BYTES_LITERAL("127.0.0.1"), Slot,
        Pop, 3, &C, &Route) == XREDIS_ADMISSION_ACCEPTED, "create explicit slot route");
    double Until = xrtTimer() + 1.5;
    for (;;) {
        xredisclusterroutestep S = xredisClusterRouteStep(Route);
        rrRequire(S != XREDIS_CLUSTER_ROUTE_DONE && S != XREDIS_CLUSTER_ROUTE_STEP_ERROR &&
            xrtTimer() < Until && xredisClientTrackingInfo(Target->Client, &Tracking),
            "reach the importing node before the original deadline");
        if (Tracking.Sequence == Sequence + 1 && stopIsBlocked(Control, Member)) break;
        xrtSleep(1);
    }

    if (Cancel) {
        rrRequire(xredisClusterRouteCancel(Route), "cancel while Redis holds BLPOP");
    } else {
        /* Observe the native deadline before the route can request cancellation. */
        xfuture* Pending = xredisClusterRoutePending(Route);
        stopCheckResult(rrWait(Pending), false);
        xrtFutureDestroy(Pending);
    }
    xredisclusterrouteresult V = rrDrive(Route);
    rrRequire(V.Status == (Cancel ? XREDIS_CLUSTER_ROUTE_CANCELLED : XREDIS_CLUSTER_ROUTE_TIMEOUT) &&
        V.Attempts == (Stale ? 3u : 2u) && V.Redirects == V.Attempts - 1 &&
        V.Moved == (Stale ? 1u : 0u) && V.Asks == 1 && V.UsedAsking,
        "original deadline and exactly one ASK attempt");
    xfuture* Stopped = xredisClusterRouteResultFuture(Route);
    stopCheckResult(rrWait(Stopped), Cancel);
    xredisClusterRouteDestroy(Route);

    const xbytesview Exists[] = {XRT_BYTES_LITERAL("EXISTS"), Key};
    xfuture* Ordinary = NULL;
    rrRequire(xredisSharedPoolCallAsync(Target->Pool, Exists, 2, 10000, &Ordinary) ==
        XREDIS_ADMISSION_ACCEPTED && xrtFutureState(Ordinary) == XFUTURE_PENDING,
        "ordinary command waits behind native drain");
    const xbytesview Push[] = {XRT_BYTES_LITERAL("RPUSH"), Key,
        XRT_BYTES_LITERAL("late\0popped"), XRT_BYTES_LITERAL("remaining\0token")};
    xfuture* F = stopAsk(Control, Push, 4);
    const xredisaskingresult* Pushed = rrWait(F);
    rrRequire(rrValue(Pushed->Query.Reply).Integer == 2, "supply exactly two tokens to the blocked list");
    xrtFutureDestroy(F);

    const xredisrequestresult* R = rrWait(Ordinary);
    xredisclusterredirect Redirect;
    rrRequire(R->Status == XREDIS_REQUEST_SERVER_ERROR && R->Delivery == XREDIS_REPLIED &&
        xredisClusterRedirectRead(R->Reply, 255, &Redirect) == XREDIS_CLUSTER_VALUE &&
        Redirect.Kind == XREDIS_CLUSTER_MOVED && Redirect.Slot == Slot &&
        Redirect.Port == Context->Nodes[0].Address.Port, "no one-shot ASKING flag leaks to the following operation");
    xrtFutureDestroy(Ordinary);
    xredisclientinfo After = {.Size = sizeof(After)};
    rrRequire(stopClientId(Target->Pool) == Member && xredisClientInfo(Target->Client, &After) &&
        After.DiscardedReplies == Before.DiscardedReplies + 1, "same connection drains exactly one late reply");
    stopCheckResult(rrWait(Stopped), Cancel);

    const xbytesview Range[] = {XRT_BYTES_LITERAL("LPOP"), Key};
    F = stopAsk(Control, Range, 2);
    const xredisaskingresult* Left = rrWait(F);
    xredisreplyvalue Token = rrValue(Left->Query.Reply);
    xbytesview Expected = XRT_BYTES_LITERAL("remaining\0token");
    rrRequire(Token.Type == XREDIS_REPLY_BULK_STRING && Token.Data.Size == Expected.Size &&
        !memcmp(Token.Data.Data, Expected.Data, Expected.Size), "blocked mutation consumed exactly the first token");
    xrtFutureDestroy(F);
    F = stopAsk(Control, Exists, 2);
    rrRequire(rrValue(((const xredisaskingresult*)rrWait(F))->Query.Reply).Integer == 0, "list is empty");
    xrtFutureDestroy(F);
    return Stopped;
}

int main(int Argc, char** Argv)
{
    if (Argc != 7) return 2;
    uint16 Ports[3];
    for (unsigned I = 0; I < 3; ++I) {
        unsigned long Port = strtoul(Argv[I + 1], NULL, 10);
        if (!Port || Port > 65535 || strlen(Argv[I + 4]) != 40) return 2;
        Ports[I] = (uint16)Port;
    }
    xnetengineconfig Config;
    xrtNetEngineConfigInit(&Config);
    Config.Workers = 2;
    xnetengine* Engine = xrtNetEngineCreate(&Config);
    rrRequire(Engine && xrtNetEngineStart(Engine), "start native engine");
    rrnode Control = {0};
    stopConnect(&Control, Engine, Ports[1], XREDIS_INIT_RESP3);
    stopVerifyPeer(&Control, Argv[5]);
    xbytesview Key = XRT_BYTES_LITERAL("xrt-owned:stop:{fixed}\0list");
    uint16 Slot;
    rrRequire(xredisClusterKeySlot(Key, &Slot), "shared migrating test slot");
    xfuture* Results[8];
    size_t Count = 0;
    for (unsigned Version = 0; Version < 2; ++Version) {
        rrcontext Context = {0};
        for (unsigned I = 0; I < 3; ++I) {
            stopConnect(&Context.Nodes[I], Engine, Ports[I], Version ? XREDIS_INIT_RESP3 : XREDIS_INIT_RESP2);
            stopVerifyPeer(&Context.Nodes[I], Argv[4 + I]);
        }
        rrRequire(xredisClientTrackingObserve(Context.Nodes[1].Client, 0) == XREDIS_ADMISSION_ACCEPTED,
            "observe reply ordering without sending CLIENT TRACKING");
        const xbytesview Shards[] = {XRT_BYTES_LITERAL("CLUSTER"), XRT_BYTES_LITERAL("SHARDS")};
        xfuture* F = rrCall(Context.Nodes[0].Pool, Shards, 2);
        const xredisrequestresult* R = rrWait(F);
        xredisclustertopology* Current = NULL;
        rrRequire(R->Status == XREDIS_REQUEST_OK && xredisClusterTopologyCreate(R->Reply,
            XREDIS_CLUSTER_SHARDS, NULL, &Current) == XREDIS_CLUSTER_VALUE, "actual Cluster topology");
        xrtFutureDestroy(F);
        xredisclustertopology* Stale = rrStale(Ports[2], Slot);
        for (unsigned Case = 0; Case < 4; ++Case) {
            bool StaleFirst = (Case & 2u) != 0, Cancel = (Case & 1u) != 0;
            Results[Count++] = stopOne(&Context, Control.Pool, StaleFirst ? Stale : Current,
                Slot, Key, StaleFirst, Cancel);
            printf("RESP%d topology=%s stop=%s late_pops=1 ordinary_moved=1\n",
                Version ? 3 : 2, StaleFirst ? "stale" : "current", Cancel ? "cancel" : "timeout");
        }
        xredisClusterTopologyRelease(Stale);
        xredisClusterTopologyRelease(Current);
        for (unsigned I = 0; I < 3; ++I) stopClose(&Context.Nodes[I]);
    }
    stopClose(&Control);
    rrRequire(Count == 8 && xrtNetEngineStop(Engine) && xrtNetEngineDestroy(Engine), "join native engine");
    for (size_t I = 0; I < Count; ++I) {
        stopCheckResult(rrWait(Results[I]), (I & 1u) != 0);
        xrtFutureDestroy(Results[I]);
    }
    puts("[PASS] real Cluster ASK stop: 8 cases");
    return 0;
}
