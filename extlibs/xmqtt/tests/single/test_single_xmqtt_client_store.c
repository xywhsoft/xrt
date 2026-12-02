#define XMQTT_MODULE_XMQTT_CLIENT_STORE
#define XMQTT_MODULE_XMQTT_CLIENT_DIAL
#define XMQTT_MODULE_XMQTT_STORE_SESSION
#define XRT_MODULE_VFS
#define XRT_MODULE_MEMORY_STATS
#include <xmqtt/features.h>
#define XRT_IMPLEMENTATION
#include "../../../../single/xrt.h"
static void xmqttRequestNativeDrop(ptr Data,cbytes Bytes,size_t Size);
static xatomic32 cgReplayBlock,cgReplaySeen;
static xnetresult cgReplaySendRef(xnetstream* Stream,cbytes Data,size_t Size,xnetreleaseproc Release,ptr User)
{
    /* These cases send one byte at a time. Hold the first byte of a DUP QoS 1
     * or 2 PUBLISH while leaving the real TCP receive path and writer active. */
    if(Release==xmqttRequestNativeDrop&&xrtAtomic32Load(&cgReplayBlock,XMEMORY_ACQUIRE)&&
       Size==1&&(Data[0]==0x3a||Data[0]==0x3c)){
        xrtAtomic32Store(&cgReplaySeen,1,XMEMORY_RELEASE);
        return XNET_RESULT_AGAIN;
    }
    return xrtNetStreamSendRef(Stream,Data,Size,Release,User);
}
#define xrtNetStreamSendRef cgReplaySendRef
#define XMQTT_IMPLEMENTATION
#include "../../../../single/extlibs/xmqtt.h"
#undef xrtNetStreamSendRef
#define XMQTT_CLIENT_STORE_SINGLE_TEST
#include "../test_client_store.c"
