# Service extension performance comparison

Measured 2026-12-03 from the Git archive of `104b4457` with GCC `-O2 -Werror`.
Windows ran on the Ryzen 5 5600 host. Ubuntu 24.04 ran native Linux binaries
inside a six-vCPU WHPX guest on the same host. Redis clients on Windows shared
one SSH relay to a pinned Redis peer on guest loopback. Other traffic used
local loopback on the measured platform. Host activity and the relay affect
timing. Compare the arms within each profile.

The 72-hour requirement was removed in `59289a72`. This campaign records
paired measurements and failed runs. The remaining release-performance gates
include repeatable tail latency and coverage of additional workload profiles.

## Findings

- **xredis.** At 36,000 TCP offers/s on Ubuntu, both clients finished every
  request in the first campaign. Median P99 was 109 µs for xredis and 50.1 µs
  for Hiredis. CPU cost was 46.1 and 27.8 µs per successful operation,
  respectively. An independent run at the same rate exhausted benchmark
  credits in both arms. Windows verified every request at 2,000 TCP offers/s.
  The higher rates hit the relay/window limit and both arms had missed offers.
  At 12,000 TLS offers/s on Ubuntu, xredis verified all five measured runs
  and Hiredis missed 160 offers in one run.
- **xmqtt broker.** Exact QoS 2 routing delivered 32,000 messages/s over TCP
  and 24,000/s over TLS on both platforms. On Ubuntu exact TCP and TLS
  profiles, xmqtt used more broker CPU per delivery than Mosquitto.
  At 10,000 idle clients xmqtt used 19.4 MiB of incremental RSS on Ubuntu
  versus 47.9 MiB for Mosquitto. Both completed the 1,000-client reconnect
  wave in all five trials. On Windows xmqtt passed five 10,000-client
  trials. The pinned Mosquitto executable timed out around connection
  8,200 in all five. On Ubuntu the Mosquitto wildcard routing observer
  rejected one of five runs at 4,000 offers/s and four of five in a
  separate campaign at 2,000 offers/s. The rejected runs did not meet the
  subscriber count/order check.
- **xmqtt client.** Both MQTT 5.0 TCP publishers completed every measured
  publication, totaling 480,000. Windows median confirmed goodput at
  6,000 QoS 2 offers/s was about 6,000/s for xmqtt and 3,790/s for Paho.
  Both reached about 6,000/s on Ubuntu QoS 2. The Ubuntu QoS 1 profile at
  6,000/s showed a larger xmqtt P99. Tail variation limits these comparisons.
- **xrpc.** Duplex and minimal Dispatch both delivered every measured
  response, totaling 5,120,000. Both processed 32,000 and 64,000 TCP calls/s
  on both platforms in single-document and true JSON-RPC batch modes.
  Tail results varied across runs. The CPU figures measure the observer
  process. The worker CPU is outside this measurement.
- **xcron.** The scheduler and direct XRT EventWaiter path verified all
  696,320 callbacks in exact order. The scheduler used more measured CPU
  per callback in each cohort. Each arm recorded 160 timing waves in
  each platform and cohort. P99.9 is the maximum observed sample in
  these cohorts and has insufficient support for release acceptance.

## Method

Redis 8.0.5 and Hiredis 1.3.0 used eight RESP3 connections, a 256-credit
window, one xredis worker, and binary 1-KiB payloads. Each connection
ran three GETs per SET. The Linux TLS comparison used TLS 1.3
AES-128-GCM/X25519 and Hiredis with OpenSSL 3.0.13.

Mosquitto 2.1.2 and Paho MQTT C 1.3.15 used MQTT 5.0. The publisher
comparison used 32-byte messages and a 16-credit window. The broker
routing comparison used four publishers, eight subscribers, 128-byte
messages, a 16-message window, and persistence disabled. The shared-filter
case used two groups. Connection capacity used one broker CPU and 32
concurrent connection starts. The observer checked a two-second idle
period, excess-client admission and recovery after 10% reconnect churn.

The RPC arms used two workers, eight TCP connections, eight calls per
scheduled write group, and 16 groups in flight per connection. Both arms
used the same framing and native observer. Cron compared the optional
blocking scheduler with an app-known cohort driven directly by the same
precision XRT waiter. The 64-job case includes 960 dormant jobs. Each
Cron process recorded 32 one-second waves.

All paired tests alternated arms and used five measured trials per arm.
Throughput and timing columns give medians across measured runs. Each
operation's end-to-end time starts at its scheduled offer. A dagger marks
a relative median absolute deviation of at most 3% and an inner range
of at most 6% for the displayed metric within that arm. Goodput under a
fixed offer rate measures delivered workload at that rate. Redis overload
rows report successful-reply latencies and include accounted rejections.
Windows Redis TLS, MQTT client TLS/subscription comparisons, and the full
reconnect and durability workload matrix are outside this campaign.

## Evidence

The source and dependency identities, build receipts, exact commands, raw
samples, and stderr are in `F:/CodexTestData/service-extensions-performance-104b4457`.
`analyze.py` independently replays the timing samples and delivery counts
in 32 reports. `independent-replay.json` holds the full P50/P95/P99/P99.9,
CPU, request and delivery counts, variation, and explicit failures.
The tables below show selected results.

## Request and delivery measurements

| Platform | Profile | Implementation order | Goodput/s | P99 µs | P99.9 µs |
| --- | --- | --- | --- | --- | --- |
| Ubuntu | Redis TCP, 12k/s | xredis / hiredis-1.3.0 | 12,000.126 † / 12,000.349 † | 113.566 / 67.881 | 225.269 / 103.903 |
| Ubuntu | Redis TCP, 36k/s | xredis / hiredis-1.3.0 | 35,998.248 † / 36,000.32 † | 109.316 † / 50.08 † | 138.232 / 69.697 |
| Ubuntu | Redis TCP, 36k/s repeat with overload | xredis / hiredis-1.3.0 | 14,590.263 / 28,683.021 | 43,064.765 / 23,908.601 | 45,526.625 / 26,544.209 |
| Ubuntu | Redis TLS, 2k/s | xredis / hiredis-1.3.0 | 2,000.244 † / 2,000.299 † | 358.746 / 257.579 | 960.173 / 554.332 |
| Ubuntu | MQTT broker TCP exact QoS 2 | xmqtt / mosquitto | 32,000.177 † / 31,997.295 † | 638.751 / 1,652.492 | 1,470.746 / 3,437.178 |
| Ubuntu | MQTT broker TLS exact QoS 2 | xmqtt / mosquitto | 23,991.355 † / 23,988.804 † | 3,021.256 / 3,460.734 | 4,238.869 / 4,733.202 |
| Ubuntu | MQTT client TCP QoS 2, 6k/s | xmqtt / paho | 5,999.847 † / 5,999.995 † | 480.932 / 1,015.675 | 716.663 / 2,508.436 |
| Ubuntu | RPC batch, 64k/s | duplex / dispatch | 63,992.805 † / 64,000.636 † | 266.984 / 188.359 | 1,435.641 / 1,600.83 |
| Windows | Redis TCP relay, 2k/s | xredis / hiredis-1.3.0 | 2,000.058 † / 1,999.773 † | 5,569.3 / 21,853.9 | 8,879.9 / 31,690 |
| Windows | MQTT broker TCP exact QoS 2 | xmqtt / mosquitto | 32,001.698 † / 32,000.341 † | 1,437.3 / 2,874.7 | 6,108.6 / 6,999 |
| Windows | MQTT broker TLS exact QoS 2 | xmqtt / mosquitto | 23,993.366 † / 23,963.608 † | 5,718.733 / 9,121 | 7,357.4 / 11,010.967 |
| Windows | MQTT client TCP QoS 2, 6k/s | xmqtt / paho | 6,000.407 / 3,790.514 | 87,480.334 / 642,437.967 | 94,660.734 / 648,122 |
| Windows | RPC batch, 64k/s | duplex / dispatch | 64,003.885 † / 64,004.416 † | 335.9 / 357.3 | 877.6 / 1,102.2 |

## MQTT broker capacity

The implementation order is xmqtt / Mosquitto.

| Platform | Connections | Completed | Idle RSS increase MiB | Connect/s | Reconnect/s |
| --- | --- | --- | --- | --- | --- |
| Windows | 1,000 | 5/5 / 5/5 | 2.738 † / 5.523 † | 5,533.419 † / 5,640.349 | 5,629.648 † / 5,095.386 |
| Windows | 10,000 | 5/5 / 0/5 | 26.148 † / — | 5,270.182 / — | 5,485.47 † / — |
| Ubuntu | 1,000 | 5/5 / 5/5 | 1.953 † / 4.785 † | 5,595.918 † / 6,799.422 | 6,799.017 / 5,970.709 |
| Ubuntu | 10,000 | 5/5 / 5/5 | 19.41 † / 47.887 † | 6,492.139 / 6,968.432 | 6,367.365 † / 7,448.238 |

## Cron wait cohorts

The implementation order is xcron / direct XRT waiter.

| Platform | Active jobs | Last callback P99 lateness ms | CPU per callback |
| --- | --- | --- | --- |
| Windows | 64 | 29.888 / 46.297 | 1,424.644 / 983.452 cycles |
| Windows | 1024 | 30.650 / 37.904 | 82.896 / 76.336 cycles |
| Ubuntu | 64 | 4.919 / 2.485 | 647.326 / 462.969 ns |
| Ubuntu | 1024 | 20.361 / 16.693 | 39.298 / 36.352 ns |
