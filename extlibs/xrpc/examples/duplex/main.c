#include <xrpc.h>
#include <stdio.h>
#include <string.h>

typedef struct echojob {
    uint64 Token;
    size_t IdBytes, ParamsBytes;
    char Id[64], Params[128];
} echojob;

/* Request views are borrowed for this callback. Keep just the fields the
 * APP needs to build its reply later. */
static bool deferEcho(uint64 Token, xstrview Input, xbytesview Context,
    const xrpcdocument* Document, const xrpcmessage* Messages, ptr Data)
{
    (void)Input;
    (void)Context;
    echojob* Job = Data;
    if (Job->Token || !Document || Document->Batch || Document->Count != 1 ||
        Messages[0].Kind != XRPC_MESSAGE_CALL) return false;

    const xstrview Method = Messages[0].Method.Raw;
    const xstrview Id = Messages[0].Id.Raw;
    const xstrview Params = Messages[0].Params.Raw;
    if (Method.Size != sizeof("\"echo\"") - 1 || memcmp(Method.Data, "\"echo\"", Method.Size) ||
        Id.Size > sizeof(Job->Id) || Params.Size > sizeof(Job->Params)) return false;

    memcpy(Job->Id, Id.Data, Id.Size);
    if (Params.Size) memcpy(Job->Params, Params.Data, Params.Size);
    Job->IdBytes = Id.Size;
    Job->ParamsBytes = Params.Size;
    Job->Token = Token;
    return true;
}

static bool replyEcho(xrpcduplex* Server, const echojob* Job)
{
    char Wire[256];
    size_t Bytes;
    xrpcoutgoing Reply = {
        .Kind = XRPC_MESSAGE_RESULT,
        .Id = {Job->Id, Job->IdBytes},
        .Result = Job->ParamsBytes ? (xstrview){Job->Params, Job->ParamsBytes} : XRT_STR_LITERAL("true")
    };
    return xrpcEncodeWrite(Wire, sizeof(Wire), &Reply, 1, false, NULL, &Bytes) &&
        xrpcDuplexReply(Server, Job->Token, (xstrview){Wire, Bytes}) == XRPC_DUPLEX_ACCEPTED;
}

static bool transfer(xrpcduplex* From, xrpcduplex* To)
{
    uint64 Token;
    xrpcduplexoutput* Output = NULL;
    if (xrpcDuplexNext(From, &Output, &Token) != 1) return false;
    bool OK = xrpcDuplexStarted(From, Token) && xrpcDuplexSent(From, Token) &&
        xrpcDuplexReceive(To, xrpcDuplexOutputWire(Output), (xbytesview){0}) == XRPC_DUPLEX_ACCEPTED;
    xrpcDuplexOutputRelease(Output);
    return OK;
}

static bool closeEndpoint(xrpcduplex* D)
{
    return !D || (xrpcDuplexClose(D, XRPC_CALL_CLOSED) &&
        xrpcDuplexStep(D) && xrpcDuplexDestroy(D));
}

int main(void)
{
    xrpcduplex *Client = NULL, *Server = NULL;
    xfuture* Call = NULL;
    xrpcduplexconfig Config;
    echojob Job = {0};
    const xstrview Expected = XRT_STR_LITERAL("[42]");
    if (!xrpcDuplexConfigInit(&Config)) return 1;
    Config.MaxIncoming = 1;
    Config.OnRequest = deferEcho;
    Config.User = &Job;
    bool OK = xrpcDuplexCreate(NULL, &Client) && xrpcDuplexCreate(&Config, &Server) &&
        xrpcDuplexCall(Client, XRT_STR_LITERAL("echo"), Expected, 5000, &Call) ==
            XRPC_DUPLEX_ACCEPTED &&
        xrpcDuplexStep(Client) && transfer(Client, Server) && Job.Token &&
        replyEcho(Server, &Job) && transfer(Server, Client);
    const xrpccallresult* Result = OK ? xrtFutureValue(Call) : NULL;
    xrpcresponseinfo Info = {.Size = sizeof(Info)};
    OK = Result && Result->Status == XRPC_CALL_OK && Result->Delivery == XRPC_REPLIED &&
        xrpcResponsesInfo(Result->Responses, &Info) && Info.Count == 1 && Result->Index == 0 &&
        Info.Messages[0].Result.Raw.Size == Expected.Size &&
        !memcmp(Info.Messages[0].Result.Raw.Data, Expected.Data, Expected.Size);
    if (Call) xrtFutureDestroy(Call);
    bool ClientClosed = closeEndpoint(Client);
    bool ServerClosed = closeEndpoint(Server);
    if (!OK || !ClientClosed || !ServerClosed) return 2;
    puts("APP completed a deferred JSON-RPC echo");
    return 0;
}
