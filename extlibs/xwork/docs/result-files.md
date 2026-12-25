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
`max_bytes` accepts 256 through 12288. `start_line`/`max_lines` select ranges;
`offset` is an exclusive alternative to `start_line`, in original file bytes.
The next offset always ends at a complete UTF-8 scalar, including long lines.
Image passthrough retains its separate image size limit.

### Planning text before dispatch

The agent takes `xwork_result_limits` by value. BatchBytes defaults to 48 KiB.
Each call gets an equal share in model order, with remaining bytes assigned
from the start. MaxBytes and the tool class cap can narrow the share.
The default class limits are 12 KiB plus 64 bytes for read, 8 KiB for
search, process and delegation, 3 KiB for mutation and 12 KiB for other tools.
Limits cover the model's text including status and tool name. Image bytes and
captured files have separate bounds. A batch that cannot fit the required
envelopes is rejected before any tool starts.

The plan and execution context expose the resulting body allowance through
`iInlineBytes`. Process previews account for JSON escaping. Capture and storage
limits stay independent, and a tool argument cannot widen the preview.
A new attempt uses the original batch position even after partial delivery.

### Referencing earlier reads

A completed text file or explicitly completed line range carries an identity
derived from its authority, resolved path, decoding and range. The page version
is a short digest of the decoded, numbered content. The ledger stores the exact
body offset and length separately from headers, so an encoding notice cannot
move the comparison boundary. Partial byte pages and result-file reads remain
independent pages.

Only the new message can be shortened, and only if the earlier complete result
is active. An unchanged file can refer to that result. Equal line counts allow
replacement lines when they save bytes. Otherwise the new full version becomes
the baseline. A refresh bypasses reuse. Compaction keeps the original and its
references together. A read after their removal establishes a fresh baseline.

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
