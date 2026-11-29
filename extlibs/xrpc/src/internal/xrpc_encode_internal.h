#ifndef XRPC_ENCODE_INTERNAL_H
#define XRPC_ENCODE_INTERNAL_H
#include <xrpc/encode.h>
#if defined(XRPC_FEATURE_XRPC_ENCODE)
/* Internal emission into a disjoint buffer. Messages and Config must be the
 * same immutable inputs already measured and validated for exactly Bytes. */
bool xrpcEncodeWriteMeasured(ptr Output, size_t Bytes, const xrpcoutgoing* Messages,
    size_t Count, bool Batch, const xrpcencodeconfig* Config);
#endif
#endif
