# Service extension release-performance verification

Continued from the [initial comparison](service-extensions-performance-104b4457.md)
on Windows and Ubuntu. The `e9cae412` mainline changed documentation only
relative to `104b4457`. The measurements use that source archive and the
same pinned references. The Windows client, broker and observers run as
native executables. Ubuntu runs native Linux binaries in a WHPX guest.
The recorded bounds apply to these fixtures and workloads.

**Release performance is unqualified.** Fresh processes completed the selected
delivery and callback checks, but the P99 distributions in the release-critical
paths are not yet repeatable across campaigns. The 5% throughput and 10% P99
regression criteria apply to a comparable pinned baseline. This run retains
median and dispersion evidence and keeps incomplete profiles visible.
The earlier removal of the 72-hour requirement still applies.

## Redis client

The direct QEMU forwards route the Windows loopback ports to isolated Redis
8.0.5 TCP and TLS sockets, avoiding the previous per-operation SSH relay.
Both clients use the same peer and eight RESP3 connections. The comparator
uses Hiredis 1.3.0 and OpenSSL 4.1.0 for the Windows TLS path. TLS is authenticated
to a fresh CA and uses TLS 1.3 AES-128-GCM/X25519. The server's command totals
and identity are checked against the client evidence. Median P99 on overload
rows includes successful replies. See the ledger for admission and deadlines.
The Ubuntu adaptive/direct read-mode controls use the same compiled binary
and schedule. Both configurations exhausted observer credits on at least one
trial in both offered-rate groups. The 36k/s medians show about 49 µs of
client CPU per successful xredis operation in either read mode, versus
about 28 µs for Hiredis. The direct mode did not eliminate the CPU gap.

## MQTT client

Both arms used MQTT 5.0, a 32-byte payload, QoS 1/2, and Receive Maximum
1/16. TCP uses a direct protocol peer. TLS uses an authenticated connection
to Mosquitto 2.1.2 and verifies the subscriber and publisher ledgers. The
TLS raw trace joins scheduled offers to the application callback timestamps.
The Ubuntu plaintext Mosquitto relay is separate diagnostic evidence. Its
forwarding observer rejected samples in both arms. Direct TCP comparisons
completed the four profiles on Ubuntu. The relay results remain in the evidence.
All four Windows TLS profiles passed in the initial campaign. The Windows
repeat failed one xmqtt trial in QoS 1 / window 1 and one in QoS 2 / window
16. In both, the broker confirmed and drained every measured delivery before
the xmqtt client returned an unsuccessful DISCONNECT outcome. Paho completed
both matching trials. The Ubuntu TLS QoS 2 / window 16 campaign also had a
distinct offer-deadline failure. A Windows TLS timing pass therefore leaves a
client teardown stability issue open.

## RPC

The new runs capture complete worker-process user and kernel CPU, including
connection setup and the warm-up, divided by measured calls. The prior report
measured the observer separately. Replays check response count and trace
hash. The offered rates are 32,000 and 64,000 calls/s. Stream and batch use
the same app and the same native observer for Duplex and Dispatch.

## Cron

Blocking scheduler and direct XRT EventWaiter were rerun for 1,024 jobs.
The report pools 48 waves from each of five new processes per arm, for
240 observed timing waves per arm and platform. The CPU measurements use
Windows process cycles or Ubuntu process CPU time. P99.9 still reflects the
maximum measured wave at this sample size.

## Evidence

Receipts, exact commands, failed samples, raw results and the independent
audit are in `F:/CodexTestData/service-extensions-release-performance-e9cae412`.
`qualification-audit.json` records accepted and failed profiles, measured
medians, variation, and the source of each replay. Reliability and absolute
performance are assessed within an individual configuration. Cross-platform
timing is descriptive. A quiet, dedicated comparison host remains necessary
for those tails with excessive variation. This round leaves MQTT TLS
publisher comparisons and the full load, reconnect, and crash-recovery
profile matrix open.


## Windows Redis direct comparison

Order is xredis / Hiredis.

| Platform | Profile | All trials verified | Server ledger verified | Goodput/s | P99 ms | Completed fraction |
| --- | --- | --- | --- | --- | --- | --- |
| Windows | redis-tcp-2000 | no | yes | 2,000.068 / 1,979.742 | 52.682 / 53.983 | 1 / 1 |
| Windows | redis-tcp-12000 | no | yes | 11,902.099 / 11,515.493 | 23.297 / 93.44 | 0.992 / 0.962 |
| Windows | redis-tls-2000 | yes | yes | 2,000.193 / 1,999.454 | 11.667 / 14.281 | 1 / 1 |
| Windows | redis-tls-6000 | no | yes | 5,763.868 / 5,042.848 | 81.139 / 117.063 | 0.99 / 0.86 |

## MQTT subscriber comparison

Order is xmqtt / Paho C.

| Platform | Profile | All trials verified | Goodput/s | Application P99 ms | Repeatable P99 |
| --- | --- | --- | --- | --- | --- |
| Windows | tcp-q1-w16 | yes | 2,993.879 / 3,000.509 | 14.041 / 39.207 | no |
| Windows | tcp-q2-w1 | yes | 1,198.113 / 1,200.539 | 28.466 / 24.341 | no |
| Windows | tcp-q2-w16 | yes | 3,000.35 / 3,000.395 | 19.99 / 19.46 | no |
| Windows | tls-q1-w1 | no | 1,199.705 / 1,194.996 | 29.583 / 30.45 | no |
| Windows | tls-q1-w16 | yes | 2,372.507 / 2,840.006 | 411.185 / 151.219 | no |
| Windows | tls-q2-w1 | yes | 1,190.112 / 1,196.165 | 43.238 / 30.168 | no |
| Windows | tls-q2-w16 | no | 2,174.942 / 2,170.56 | 573.541 / 556.236 | no |
| Windows | tcp-q1-w1 | yes | 1,200.577 / 1,200.606 | 13.082 / 14.306 | no |
| Ubuntu | tls-q1-w1 | yes | 1,191.585 / 1,194.007 | 103.079 / 115.832 | no |
| Ubuntu | tls-q1-w16 | yes | 1,794.233 / 1,821.685 | 1,013.116 / 974.48 | no |
| Ubuntu | tls-q2-w1 | yes | 842.618 / 849.284 | 641.279 / 736.08 | no |
| Ubuntu | tls-q2-w16 | no | 1,187.921 / 1,047.078 | 2,266.924 / 2,790.657 | no |
| Ubuntu | tcp-q1-w1 | yes | 1,200.551 / 1,200.524 | 6.893 / 5.906 | no |
| Ubuntu | tcp-q1-w16 | yes | 3,000.427 / 2,920.837 | 9.684 / 68.381 | no |
| Ubuntu | tcp-q2-w1 | yes | 1,200.472 / 1,200.481 | 8.713 / 7.452 | no |
| Ubuntu | tcp-q2-w16 | yes | 2,998.595 / 2,916.687 | 39.901 / 11.093 | no |

## RPC worker comparison

Order is Duplex / Dispatch.

| Platform | Profile | All trials verified | Goodput/s | P99 ms | Worker CPU µs/call |
| --- | --- | --- | --- | --- | --- |
| Windows | batch:32000 | yes | 32,002.899 / 32,001.562 | 5.235 / 10.539 | 7.568 / 6.104 |
| Windows | batch:64000 | yes | 64,003.795 / 64,004.013 | 4.155 / 3.902 | 6.348 / 5.127 |
| Windows | stream:32000 | yes | 32,000.93 / 32,001.627 | 9.262 / 8.861 | 16.113 / 13.916 |
| Windows | stream:64000 | yes | 63,991.937 / 63,959.13 | 7.191 / 9.392 | 14.893 / 11.963 |
| Ubuntu | batch:32000 | yes | 31,683.365 / 31,788.147 | 70.937 / 94.942 | 11.295 / 7.367 |
| Ubuntu | batch:64000 | yes | 62,046.615 / 63,163.728 | 97.378 / 135.66 | 10.062 / 8.024 |
| Ubuntu | stream:32000 | yes | 29,758.352 / 29,272.466 | 397.567 / 205.016 | 21.739 / 16.722 |
| Ubuntu | stream:64000 | yes | 37,146.314 / 54,359.146 | 640.376 / 372.981 | 21.729 / 15.17 |

## Cron repeat cohorts

Order is xcron / direct XRT waiter. CPU units are cycles on Windows and ns on Ubuntu.

| Platform | Last-callback P99 ms | Last-callback P99.9 ms | CPU per callback | Repeatable P99 |
| --- | --- | --- | --- | --- |
| Windows | 38.726 / 32.044 | 50.935 / 40.600 | 88.019 / 80.712 | no |
| Ubuntu | 26.575 / 17.773 | 64.963 / 21.643 | 72.818 / 66.722 | no |

## MQTT broker checkpoint comparison

The workload checkpoints an app-owned offline session on graceful exit, then replays queued messages. On Windows, Mosquitto opened its TCP listener before it created the checkpoint event. The harness now waits for that named event with a bounded retry. The table uses the checked-in harness rerun. The original and diagnostic reruns remain in the audit.

| Platform | Workload | xmqtt runs | xmqtt ready ms | xmqtt replay/s | Mosquitto runs | Mosquitto ready ms | Mosquitto replay/s |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Windows | 1 × 32, QoS 1 | 5/5 | 160.166 | 12607.9 | 5/5 | 66.423 | 10526.7 |
| Windows | 8 × 128, QoS 2 | 5/5 | 221.988 | 4856.3 | 5/5 | 123.614 | 5342.9 |
| Ubuntu | 1 × 32, QoS 1 | 5/5 | 2.820 | 9348.1 | 5/5 | 4.329 | 10650.8 |
| Ubuntu | 8 × 128, QoS 2 | 5/5 | 4.117 | 6392.9 | 5/5 | 4.812 | 5261.4 |
