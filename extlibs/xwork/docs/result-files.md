# Bounded result files and recovery

`xworkToolResultWriterSaveArtifact` publishes a UTF-8 text file through the
agent's host-selected artifact store. Its metadata is borrowed from the live
writer. The publication uses anchored paths, a flushed temporary file and an
atomic exclusive hard-link publication. Persistence-disabled agents receive a policy error; callers
must return a bounded preview instead. The writer attaches the file to the
existing tool completion event without putting the full file in model history.

`read` accepts a read-only `@results/run-<20 digits>/<artifact filename>` path
within the current agent's store. It cannot mount another session's store or
write results. Text pages default to 4096 bytes including display metadata;
`max_bytes` accepts 256 through 8192. `start_line`/`max_lines` select ranges;
`offset` is an exclusive alternative to `start_line`, in original file bytes.
The next offset always ends at a complete UTF-8 scalar, including long lines.
Image passthrough retains its separate image size limit.

### Claiming an operation and delivering a result

For a pending ledger call with an authorized writable store, xwork takes an
exclusive per-operation file lock before dispatch. The claim persists a
digest of branch, turn, issued window, assistant sequence, call ID, arguments,
physical workspace, host execution scope, source, tool name, schema, strictness,
effects and implementation version. Hosts supply a stable non-secret
`sExecutionScope` and advance `uImplementationVersion` on callback changes.
The store must be private to the authorized principal. The digest detects
identity changes and corruption. It cannot authenticate untrusted storage.

After finalizing the output, xwork publishes a checksummed receipt before
TOOL_DONE and ledger append. This applies to writes and child operations as
well as reads. The receipt covers text, success, effect, optional image, and
the size and SHA-256 of the attached artifact. The bounded record is at most
16 MiB of JSON plus a 32-byte checksum. Uncommitted results remain pending on
publication failure. With persistence disabled the caller has no such receipt.

Recovery first inspects the whole pending batch. A saved candidate goes through
current authorization and identity checks. If valid, xwork delivers the original
result in call order without executing the callback or changing the preview.
A missing or damaged candidate fails closed. A committed result is no longer
pending. An unknown effect needs an explicit decision bound to both the call
and execution IDs from the current recovery snapshot. The host may acknowledge
uncertainty without retrying. An explicit retry never overrides a saved result.

`xworkRuntimeConfigureToolRecovery` declares a read safe to retry if no
completion was recorded. Mutation effects reject that declaration. Direct
calls outside a ledger batch only reuse receipts for such declared reads.

Receipts cover completed calls. An external service may accept a request and
disconnect before completion is saved; exactly-once billing in that window
requires idempotency at the service. This API does not claim otherwise.
User cancellation remains cancellation. An event callback that fails because
of persistence must set an xrt IO error before returning false; this is reported
as IO failure instead of a user stop. A false callback with no error retains
the existing cancellation contract.

Validation: `test_xwork --utf8-tool-output`, `--result-files`, and the ordinary
bounded native suite. The fixtures check byte boundaries, exact reconstruction,
runtime/store reopening, failed completion events, non-repeated callbacks,
mutation rejection, path confinement and damaged-file behavior.
