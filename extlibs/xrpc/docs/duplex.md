# APP-driven message endpoint

Select `XRPC_MODULE_XRPC_DUPLEX` for a bounded JSON-RPC endpoint. Both peers can
originate calls and receive requests at the same time. The APP owns the
transport, input framing, execution context and progress loop.

## Owner and APP request tokens

Use one serialized owner for Receive, Reply, Step, output selection and
destruction. Call, Notify, Batch and Close accept concurrent callers. A
configured Wake posts or signals the owner and can run on a submitter or
cancellation thread. Completion watches can run on the owner. Reentrant
owner mutation is refused.

Set OnRequest for a peer that handles incoming work. The handler receives
already parsed message descriptors and the original input and context views.
They are valid during the callback. Copy the inputs needed by a deferred job.
The endpoint reserves operation credit before allocating its bounded record
of the expected IDs and shape. The allocation runs outside the admission gate.
A request reserved before a concurrent Close can still reach the handler.
Allocation failure or a false handler return releases the operation credit. The handler transfers an accepted
opaque token to the APP, which may schedule work on its own executor. Keep the
token with its originating endpoint. Its slot is resolved in constant time even
for out-of-order completion. Host endpoints reserve an index sized by MaxIncoming
as part of MaxFixedBytes at creation. Client-only endpoints do not allocate it.

After the handler returns, send a reply from the owner with that token.
Preserve the exact raw IDs in request order and the enclosing object/array
shape. Omit notifications. A notification-only job completes with an empty
span. A malformed document supplies no decoded descriptors and expects a
Parse error with a null ID. xrpcDispatch provides standard sync handling
including errors and notification suppression. The runnable APP copies a
bounded job and calls xrpcDispatch outside the endpoint callback.

Wrong reply shape/ID and output quota exhaustion leave the token available
for correction or retry. Retry publication of the encoded bytes after credit
returns. The APP retires its own work on close. The endpoint releases
unanswered tokens during Step.

## Output and deadlines

Next transfers an immutable wire reference. Call Started immediately before
the first write offer, then Sent after the entire selected document has been
accepted by the transport. Release every output reference when the physical
borrow finishes. Output references and retained replies can outlive the
endpoint. A notification result reports its transport acceptance.

Step retires timed-out and cancelled calls. An expired or cancelled partial
send closes the endpoint and the APP must stop using that transport.
A Step uses one monotonic sample for its scan of attached calls when finite
deadlines exist. If a completion callback runs past another call's deadline,
the deadline stays visible in NextDeadline for the next Step. Admission, the
first send and terminal completion still check the current time.
A whole sent request can still execute remotely after local cancellation.
A result distinguishes local refusal, not sent, possibly executed, and
received reply. The APP drives at the next monotonic deadline and on Wake.
After Close, Info reports More and a current deadline when the owner can
retire attached calls, queued output or unfinished APP reply tokens. This
also applies before the first Step after Close.

A valid remote response batch can arrive in any order. The pending table
matches the complete document before allocating a result snapshot. Valid
replies to retired or unknown IDs are counted without taking result credit.
If timeout or cancellation is already due when a complete reply is matched,
the endpoint records REPLIED without allocating a snapshot. If a live call
encounters a snapshot allocation or quota error, it stays pending and the
APP can retry the same document.
The endpoint preserves typed capacity and lifetime limits for pending IDs,
in-flight APP work, retained outputs and retained results.

## Example framing

The stdio and TCP worker examples accept one JSON document per LF-terminated
record, up to 4096 document bytes excluding the delimiter. An oversized
record or EOF inside a record ends the example's stream. Replies already
sent remain available to the peer.
The TCP example continues its delimiter search at the first new byte after
each read, including when the final record spans several reads. It sends one
executor job for complete records that are already buffered. The limit is
eight records on Windows and four on other platforms. The
peer keeps one 4,097-byte input buffer and one 8,192-byte reply buffer until the
executor has retired. A single record can use the descriptors from the
endpoint's request callback. For several records, the worker prepares the
echo responses and the owner admits each record and sends its reply in order.
When the reply buffer fills, the owner sends the prepared prefix before
reusing the buffer.

The service-extensions workflow measures the TCP example on Windows and Linux
with the same fixed-arrival schedule and separate observer and APP CPU masks.
The report includes each mask, the executable and observer hashes, and per-call
timestamps. With `--auto-affinity`, the observer takes one available logical CPU
and the APP takes up to two others. `--arrival-depth` sets the number of calls
per scheduled write group (1 to 8, default 8). The offered rate counts calls.
Use `--arrival-depth 1 --window-batches 128` and `--arrival-depth 8
--window-batches 16` to compare arrival groups with the same 128-call window per
connection. Warmup keeps its eight-call groups. Reports record the window in
groups and calls, and the raw trace records the measured group depth.

## Concurrent admission benchmark

Share one client endpoint between 1, 4 or 8 submitting threads. Each thread
waits for its current reply before submitting the next call. One owner drives
the endpoint, transfers complete documents in memory, and runs the APP echo
handler. Samples start before admission and end after checking the reply,
including owner wake and queue time. The workload verifies every result and
reports throughput and P50, P95, P99 and P99.9 latency.

```sh
python tools/measure_performance.py --config extlibs/xrpc/config/performance_profiles.json --profiles xrpc_duplex_concurrent
```
