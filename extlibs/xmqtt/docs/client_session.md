# Explicit Client Session recovery (developing)

Select `XMQTT_MODULE_XMQTT_CLIENT_SESSION` and call `xmqttClientConnectSession`
with a caller-owned Session. Each connection owns its bounded receive queue.
To preserve accepted application
messages across connections, the APP takes them before destroying the old
Client and keeps their owned references. The Session factory attaches protocol
state to the Client sender and receiver on the supplied Engine. [Runnable example](../examples/client_session/README.md).

The optional [client_session_dial](client_session_dial.md) leaf adds hostname and
prepared TCP. Selecting Client Auth also enables numeric Session Auth without
Dial/TLS dependencies. The optional [client_session_tls](client_session_tls.md) leaf composes this
contract with numeric/hostname/prepared TLS and MQTT5 enhanced authentication.
Removing the Inbox parameter changes the Session factory signatures and ABI.
Update the calls and recompile applications built against the previous headers.

## Identity, ownership and reconnect

Use the same ClientId and MQTT version for CONNECT and Session. Fixed-id sessions use
the same nonempty id from creation. For MQTT5 server assignment, create a bounded
unassigned Session, use an empty first CONNECT, then use `xmqttSessionClientId`
for each reconnect. Assignment is committed only after successful CONNACK and
local Auth proof, before Ready. A local identity-cap refusal is LIMIT and leaves
the Session unbound. Once accepted proof and Session Open commit the id, a
later local close/deadline failure can still make Ready fail; the bound identity
is retained. Query it after physical retirement for every retry, including a
failed Ready, so the retry does not request a different server identity. Read the
[identity contract](session.md). Bind them to
one logical broker/security principal. Non-packet Client codec bounds must fit
the Session bounds, with the same UTF-8 policy. The connection packet cap may
increase to render an alias-expanded retained packet; Session's physical memory
budget still applies. The connection config sets its own receive and object
limits. The Session is claimed exclusively until Client Destroy, including
after graceful native close. Client Info/Take and retained packet access
remain available; public Session mutations and owner destruction are refused.
Constructor failure leaves the output unchanged and releases any claims.

QoS1/2 publication reserves Session object/id/byte capacity at public
admission, including before CONNACK. SessionInfo.Objects/LiveBytes include that
pending immutable snapshot. It is absent from protocol lists and does not set
ActiveOutgoing/HasState. A physical limit returns OVERLOADED without publishing
a Future; cancellation or failed setup releases the pending snapshot after the
actual last request reference. It is never recovered as an unsent obligation.
The sender activates it only when selecting its first output. Reservation and
encoding rollback are separate, and payload encoding holds neither gate.

Reconnect is explicit: close and destroy the old Client, then invoke the factory
again with the same Session. The old Engine may be destroyed first.
Existing obligations reserve request slots and logical outgoing bytes during
setup. Successful accepted CONNACK opens Session before readiness is published.
MQTT5 missing server state discards old protocol state; MQTT3.1.1 mismatch fails
closed until an explicit offline reset. Expired local state cannot adopt a
server-present session. A failed handshake does not extend its expiry. Actual
network termination starts expiry; a fully accepted DISCONNECT expiry override
is honored. Messages the APP has taken survive protocol reset and expiry.

Only unacknowledged sent QoS1/2 publications and incoming QoS2 identities are
protocol recovery state. Unsent requests, subscriptions, pings, application
timeouts and Futures remain scoped to their original Client. Recovered work
has no new Future and does not inflate new application admission/completion
counters. Old result/ACK objects remain valid after both Clients and passive
owners are destroyed. Interruption never implies peer receipt.

## Protocol progress and bounds

Retained PUBLISH replays with DUP, the complete logical topic and no old Topic
Alias. QoS2 after positive PUBREC resumes PUBREL. Connection negotiation and
the conservative current-connection in-flight window still bound output;
PUBREL can progress with PUBLISH quota exhausted, and queued QoS0 can progress
while old QoS1 awaits acknowledgement. Old and new outgoing identifiers share
one bounded namespace. A cancelled new selection with zero native output is
withdrawn and refunded; accepted prefixes retain their protocol obligation.

A prior-generation ACK can arrive before replay. If the selected PUBLISH has
accepted zero native bytes, the client releases the selection and its quota
reservation. A successful PUBREC advances directly to PUBREL on the same
connection. A terminal ACK completes the old flow and lets later work continue.
If the transport has accepted only a prefix, the client commits the ACK and
closes with SESSION status. A later connection continues any remaining PUBREL
obligation.

New incoming QoS 2 state commits after the selected receive queue admits the
message, under its lock and before queue publication and PUBREC. Resumed duplicates are acknowledged without another
application message. Known old PUBREL completes without consuming or refunding
a new-connection receive slot. Physical packet/request quotas and identifiers
remain charged through the actual last allocator free. Retained native sends
therefore cannot make capacity reusable prematurely. Allocation failure during
replay construction releases temporary wrappers and preserves old obligations.

## Cost and remaining work

Outgoing QoS1/2 now takes one canonical snapshot at admission. Client
and Session share its immutable wire; a non-alias native write uses one span
and retains the existing request for the native lease. The request has no private
wire buffer. Request and packet headers remain separate allocations because their
connection/Future and protocol lifetimes differ. Relative to ordinary Client,
that extra packet/header allocation and Session synchronization still have costs.
Identifier selection keeps Client Gate and Session Gate, combining the Client
and Session byte maps in32-bit groups only when the original next-id bit check
finds that id occupied. Fallback examines at most2049 groups, including
a partial wraparound, while preserving physical reservations until actual free.
There is no extra bitmap storage, initialization, allocation or atomic operation.
This improves bounded saturated/fragmented lookup, not a demonstrated steady-state
throughput gain or production performance acceptance.
Alias admission uses one additional transaction mutex in the optional driver.
All alias publishers on that Client, including QoS0 bindings, serialize capture,
encoding and successful queue publication. Failed admission never changes the
planned binding; cancelling a successfully admitted binding preserves planned
state and later sends restore the actual topic when necessary. Payload encoding
holds neither main gate, so ordinary producers/IO/close remain independent.
The alias transaction itself can wait on another alias producer; entry deadlines
include that delay. No application callback is invoked by the submitting code
under this gate. The mutex remains alive until all request/API references retire.

Full-topic alias output gathers four spans; compact output combines only small
headers and uses two spans. The immutable property/payload tail is borrowed.
Topic Alias can precede other properties; User Property order stays unchanged,
consistent with [MQTT5 section3.3.2.3.7](https://docs.oasis-open.org/mqtt/mqtt/v5.0/os/mqtt-v5.0-os.html).
When a host queue refuses the gather, one bounded scalar attempt permits progress
with a single lease. Partial frames still win over all subsequent output. There
are small header copies, native retain/release operations and alias-lock costs;
this does not establish zero-overhead or production performance acceptance.
Replay allocates one request header
per retained flow, borrows immutable packet data and gathers a DUP prefix plus
tail without copying payload or creating a Future/result allocation. Native
reference leases and reference-count operations still have costs. Session adds
bounded incoming identity storage, its existing gate and fixed driver metadata;
the optional fields/code are absent from ordinary Client-only builds. Gauges
cover requested objects, not allocator/native/kernel overhead or process RSS.

Automatic reconnect, durable
storage, cross-process recovery, complete broker recovery interoperability, elimination
of remaining allocation/locking costs and production/performance acceptance remain
required work. The local recovery tests cover both protocol versions, QoS
stages, deduplication, resets, expiry, aliases, early ACKs, zero/partial native
output, physical retirement and controlled constructor/replay allocation failure.
The closed-loop benchmarks use the same echo fixture and observer to compare
connection-local and shared receive queues with the Session attached.

Snapshots allocate in the scope active in PublishAsync. A sent packet retained
by Session keeps that scope charged across Client/Engine destruction until actual
packet retirement; closing the original connection does not release its budget.
A pending unsent snapshot refunds after its last request reference, independently
of the earlier logical Future settlement. This is requested-allocation accounting,
not allocator/native/kernel overhead or process RSS. The one-span/reference statement
is per native write: chunk/budget limits can split a frame across several calls
and loans. Replay may gather a DUP prefix and tail as two spans.
