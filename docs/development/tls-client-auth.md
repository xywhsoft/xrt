# Native TLS client certificate authentication

The Redis mutual-TLS prototype reproduced a concrete core gap: the existing
client could only send an empty certificate chain. An OpenSSL server requiring
a client certificate rejected both TLS versions. This optional core module
supplies local certificate selection and actual CertificateVerify signing for
full TLS 1.2 and TLS 1.3 handshakes. Redis integration is a separate feature.

## Contract

Select `tls_client_auth` and a concrete signing backend, such as
`tls_identity_rsa`, `tls_identity_p256`, `tls_identity_p384` or
`tls_identity_ed25519`. Record ciphers, key exchange and schedule backends remain
explicit independent selections. A custom `xtlsidentity` can use the existing
synchronous signing interface; it must obey that interface's concurrency and
failure-atomic output contract. It must not reenter or destroy the active
session. An opaque signer is not an ownership-graph leaf.

Initialize `xtlsclientauthconfigv1` with `xrtTlsClientAuthConfigInitV1`, set its
`Identity`, and call `xrtTlsClientCreateAuthV1`. Creation snapshots scalar limits
and retains the immutable identity. It does not copy its certificate DER again.
The caller can immediately release its identity, context and verifier references
after successful creation. The existing `xtlsclientconfig` ABI is unchanged.

The default `RequireCertificate=true` fails if the server does not request a
compatible certificate. With false, the session can complete without sending
an identity, including an empty Certificate when a request has no match. The
peer still decides whether to accept the supplied chain. The query
`xrtTlsClientCertificateQueuedV1` only reports successful local queueing of the
nonempty Certificate/proof flight. It does not prove transport delivery or the
server's authentication decision; TLS 1.3 local READY precedes that decision.

V1 requires a full handshake, rejects `Resume` and `ResumeOnly` and disables
ticket retention. `xrtTlsClientCreateAuthV2` accepts the same configuration
and an explicit flags argument. Zero keeps V1 behavior.

## TLS 1.3 options

- `XTLS_CLIENT_AUTH_RESUME` requires `tls_client_resume`. Keep a reference to
  the same immutable identity across connections. The client accepts a bound
  ticket only with that object, including on reissue. A newly constructed
  identity with identical DER is a different binding. Ordinary clients reject
  bound tickets. The auth factory rejects ordinary tickets. Routing, expiry,
  ALPN, verifier policy and `ResumeOnly` checks still apply. If the server
  declines the ticket, a full handshake must satisfy the configured policy.
- Only a nonempty initial proof or acceptance of a bound ticket enables
  retention. A connection authenticated solely after READY drops tickets,
  including later arrivals. This avoids guessing which messages were already
  in flight. A ticket holds a process-local non-reused ID and no signer or
  key reference. Public snapshots omit its PSK and replacing its peer chain
  is prohibited. A resumed session can satisfy `RequireCertificate` without
  queuing a new proof.
- `XTLS_CLIENT_AUTH_POST_HANDSHAKE` advertises the empty extension in both
  initial and retry ClientHello when offering TLS 1.3. Use
  `RequireCertificate=false` when the server waits for application data
  before requesting a certificate. The true setting still requires an
  initial proof or an accepted bound ticket. A compatible request is signed
  synchronously. Optional unmatched requests get an empty chain.
- The client echoes each nonempty binary request context. It remembers up to
  16 SHA-256 context digests per connection and fails on duplicates or
  overflow. A fragmented request remains pinned during output backpressure.
  The response forks the original transcript through client Finished,
  appends only this request and its proof, then uses the current client
  application traffic secret for Finished. The live record sequence advances
  only after the whole output is queued. `xrtTlsClientPostAuthCountV2` counts
  queued responses, including empty chains. Neither queue query establishes
  peer acceptance.

## Selection and limits

Creation verifies the leaf permits digital signatures and client authentication
when KeyUsage/ExtendedKeyUsage are present. It parses each certificate and
records issuer names and certificate signature schemes. Only a terminal
certificate whose self-signature actually verifies gets the self-signed trust
anchor exception. Creation does not decide whether the remote server trusts
the chain or whether its validity dates satisfy that server's policy.

Selection respects local signing preference, the requested signature algorithms,
TLS 1.2 certificate types, certificate signature algorithms, issuer-name hints,
and the TLS 1.3 KeyUsage/ExtendedKeyUsage OID filter rules. Distinguished names
use the existing semantic X.509 name comparison. Unknown OID filters are
ignored; malformed DER, duplicate OIDs and anyExtendedKeyUsage in a requested
EKU filter fail. The two certificate-signature lists have the RFC-defined
fallback relationship. Initial TLS 1.3 request context must be empty, and its
leaf certificate must be X.509 v3.

| Resource | Default | Hard maximum |
| --- | ---: | ---: |
| Certificates in the configured chain | 16 | 256 |
| Aggregate certificate DER bytes | 64 KiB | 16 MiB |
| TLS 1.2 raw signing transcript bytes | 1 MiB | 16 MiB |
| Authority hints in one request | bounded by peer framing | 256 |
| OID filters in one request | bounded by peer framing | 64 |
| EKU values in one filter | bounded by peer framing | 128 |

Context handshake and send limits also apply. The whole local authentication
flight must fit the send limit. Plaintext/protected records split at 16 KiB;
large certificate messages can cross records without changing message framing.

## Ordering, backpressure and failure

TLS 1.2 captures raw handshake messages because the existing signer receives
the full to-be-signed content. This supports different PRF/signature hashes and
pure Ed25519. EMS is derived through ClientKeyExchange, before CertificateVerify;
client Finished includes the proof. The raw transcript is bounded, allocated
only after TLS 1.2 negotiation, and cleared after the client flight is queued.

TLS 1.3 verifies server Finished before invoking the local signer. Its proof
uses the client context string and the transcript through the local Certificate.
Application traffic secrets bind server Finished; client Finished and the
resumption master calculation also include the local Certificate/proof.

The flight is admitted using the key's maximum signature encoding before any
private-key operation. Output backpressure pauses before consuming the trigger
message. Local keys/transcripts and the whole wire flight commit only after a
single successful output ownership transfer. An error after signing is terminal;
it cannot retry the private-key operation. All temporary private material and
plaintext/wire flight allocations are cleared on cleanup. New signer errors
remain failures even if a signer returns success; an older ambient thread error
is isolated and restored on successful selection/signing.

## Reproducible independent peer

```text
python tools/test_tls_client_auth.py --regression --report out/tls-client-auth.json
python tools/build.py --suite tls_client_auth_tests,tls_client_tests,tls_server_tests,tls_client_resume_capacity_tests,tls_client_auth_examples --cflag=-O2 --jobs 1
```

The Python runner generates short-lived CA/server/client keys only in temporary
directories and uses Python ssl/OpenSSL as an independent verifier. Its full
matrix includes RSA/P-256/P-384/Ed25519, AES-128-GCM/AES-256-GCM/ChaCha20-Poly1305,
both versions, a certificate exceeding 16 KiB, absent certificate requests and
TLS 1.3 HelloRetryRequest. The peer checks the certificate DER, binary
application data, ALPN and close_notify. The wrapper counts signing calls.
Each nonempty proof requires one signature. A bound resumption by itself
requires none. Reports pin source, header, helper, manifest, compiler and
library hashes.

## V2 core acceptance (2026-12-14)

- Independent OpenSSL 3.0.16 on Windows x64 and 3.5.5 on Ubuntu under WSL
  each passed 41 authentication cases and 60 compatibility regressions.
  The matrix includes two successive resumptions on both SHA-256 and
  SHA-384, post-handshake authentication after resumption, and two delayed
  requests separated by a KeyUpdate with RSA, P-384 and Ed25519. A client
  with no initial proof retained no tickets.
- Windows GCC 16.2 at `-O2` passed 25 programs in the combined suite, plus
  the standalone single-header test added for builds without resumption.
  The TLS 1.3 auth and no-resumption tests also passed on Windows with
  32-bit GCC. The no-resumption test passed with Windows TCC.
- Ubuntu under WSL with GCC 15.2 at `-O1` and ASan/UBSan passed the auth,
  capacity and example suites (seven programs) and the separate
  no-resumption single-header test. Use `--cflag=-fsanitize=address,undefined`
  and `--cflag=-fno-omit-frame-pointer` to repeat the sanitizer checks.
- In-memory peers check wrong-identity rejection with identical DER, signer
  release while a ticket is still held, a 255-byte context, fragmentation
  across output stalls, empty replies, context reuse, the request limit,
  interrupted messages and failures before and after signing.
- The five auth functions, one config type and eleven constants pass
  the module documentation check. The repository-wide detailed API check
  still reports 310 pre-existing issues, down from 314 at `162be935`.
  The four resolved items describe ticket capacity and peer certificates.
- These results cover the core module. Native Linux, macOS and downstream
  application releases retain their own platform and integration gates.

## Costs

The optional feature adds one private state pointer only to closures selecting
it, including sessions using the old factory in such a closure. It allocates
one state/entry/metadata block for authenticated sessions, retains one identity reference,
parses the chain and performs bounded name/OID/signature-list scans. TLS 1.2
adds geometrically grown raw transcript storage and copies. The TLS 1.3 path
uses its existing transcript hashes and adds no raw transcript buffer. Both
versions build bounded plaintext and a whole wire flight; native output queue
metadata and crypto/signature backend allocations still apply. Large flights
require one AEAD operation per record. Authentication introduces no application
message virtual dispatch, new runtime or worker lock. These are actual structural
costs, not a zero-overhead or pinned throughput/tail-latency result.

In builds combining auth and client resumption, each identity creation
reserves one unique 64-bit ID with a relaxed atomic compare/exchange. Each
bound ticket stores the ID. Post-handshake clients reserve context history
and retry bookkeeping in the same auth allocation. They hash and compare
one context per request, with no per-application-record signing work.

### Historical layout measurements (V1, 2026-10-29)

Windows/WSL x64 layout probes measure public client config at 88 bytes in all
cases. `tls_client_resume` role state is 728 without / 736 with authentication
selected; production `xredis_tls` is 1240 / 1248. The auth state is 448 bytes,
each certificate entry 32 and metadata 24, giving a 504-byte single-leaf block.
An already-selected auth/test closure with a warmed RSA identity measures two
logical XRT allocations / 2908 live bytes for the old factory and three / 3380
for the auth factory. The net 472-byte difference includes the added 504-byte
block and removal of four eight-byte native ticket slots. Native allocation
sizes are 2657 / 2625 respectively. Destruction adds no allocation and restores
the tracked live count/bytes in this probe. Setup, initial cold OS resources,
handshake signing and allocator overhead outside XRT's logical counters are
outside this particular window. WSL's probe also uses ASan/UBSan.

When authentication is compiled in but unused, cold handshake/cleanup paths
still take conditional checks and calls into the auth transcript/selection
helpers. State-layout growth, these calls, metadata scans, native in-place
encoding checks/calls, raw TLS 1.2 copies, identity reference bookkeeping and
backend temporaries are real costs. No application-message dispatch was added.

## Verified slice (2026-10-29)

- Windows GCC 16.2 O2 and WSL GCC 15.2 O2 ASan/UBSan each pass 13 modular and
  eight single-header programs in the combined client/server/auth suite.
- Each platform's independently rebuilt peer library passes 34 local
  authentication cases and 60 existing-role/empty-certificate regressions.
  Windows uses Python/OpenSSL 3.0.16, WSL OpenSSL 3.5.5. The final common input
  fingerprint is `893cf6c40f236b4875ef3c6071b613a396eee60a8a57dc7752699b090d1c9dd3`.
- The auth tests sweep 96 factory, 128 TLS 1.3 flight and 160 TLS 1.2 flight
  allocation prefixes. Hit failures roll back allocations, transcript and
  record epochs; prefixes beyond a flight's allocations also verify success.
  Other cases check actual RSA proof verification, EMS/Finished ordering,
  sign-once backpressure, checked callback errors, stale diagnostics, bad server
  Finished, retained identity lifetime, opaque ownership and CA/OID selection.
- The three new APIs, one type and eight constants have complete symbol
  documentation. The detailed TLS checker retains exactly the same 77 older
  missing-section/type issues as HEAD; it is not reported as green.
- Windows and WSL static/shared production auth packages pass their stock
  consumer and a separate consumer linking/exercising all three new APIs.
  The factory example passes Windows O2 and WSL O2 ASan/UBSan. Both existing
  Redis TLS modular programs also pass on both platforms (WSL ASan/UBSan).
  Feature trim and full generated-header consistency pass. Core plus the four
  service declaration headers compile together and preserve the caller's
  authentication feature selection.

The factory/ownership example is deliberately a ClientHello-only tour;
`tools/test_tls_client_auth.py --regression --report ...` exercises full real
certificate authentication. The example's shared embedded identity helper
requires `tls_identity_builtin`; this does not expand the production auth module.
All extension declaration headers are regenerated for the new feature restore
guard. Some also reconcile an older missing `NET_FILE_FUTURE` restore guard;
these are generator outputs, not hand-edited implementations.

See [RFC 5246](https://www.rfc-editor.org/rfc/rfc5246.html#section-7.4.8),
[RFC 8446 certificate proofs](https://www.rfc-editor.org/rfc/rfc8446.html#section-4.4.3),
[tickets](https://www.rfc-editor.org/rfc/rfc8446.html#section-4.6.1) and
[post-handshake authentication](https://www.rfc-editor.org/rfc/rfc8446.html#section-4.6.2).
