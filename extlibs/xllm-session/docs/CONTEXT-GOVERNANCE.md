# Model profiles and context governance

## Binding the model request

For an agent call, claim the session, borrow the message view, add tools and
select the route. Derive `xllm_request_conditions` with
`xllmClientRequestConditions` and pass that value and the borrowed view to
`xllmSessionBindRequest` before sending. Failure requires aborting the model
claim. The binding journals a change in authority, model, system instructions,
tool definitions or controls before invalidating the previous usage anchor.
Repeated binding with identical conditions is a no-op.

`uActiveTokens` includes estimated messages and `uToolTokens`. `uDemandTokens`
uses the reported fill plus only newly appended messages when that observation
is valid. Both cache reads and the schema share are already in that fill.
Summary requests use their own budget and never bind to the main view.

## Model profiles

`xllm_model_profile` is a non-secret contract for one model. It declares the
provider dialect, capabilities, window accounting mode, context/input/output
limits, and recommended output/summary reserves. Endpoint URLs and API keys
remain in `xllm_client_config`.

Built-in profile snapshots currently include `glm-5`, `glm-5.1`, and
`glm-5.2`. The GLM-5.2 coding profile uses a 1,000,000-token shared context
window and a 131,072-token output ceiling. GLM-5/5.1 use 204,800 and 131,072.
These values are data, not hidden constants: a host can inspect the profile or
provide a validated custom profile.

When `xllm_client_config.pModelProfile` is set, client creation and every model
request fail before transport if the selected model, requested output limit, or
required tool/reasoning/stream capability is outside the profile contract.
The caller re-applies its selected profile and capacity limits after recovery.
A change of profile ID, provider or model invalidates the usage anchor. The
journal records this transition even if the next model call never completes.

## Window accounting

The caller commits the final representation of each tool result exactly once.
The session checks pairing and never shortens an earlier result. A valid usage
anchor needs both input and output counts. Only later entries contribute to
growth. Cache reads already count towards input capacity. Check
`bCacheReadReported` before interpreting a zero. Pinned insertions, profile
switches, rewinds and compaction advance the window and invalidate prior counts.

## Compaction quality gate

Session pressure thresholds must be finite and satisfy
`0 < fCompactTrigger <= 1`; invalid values reject creation with
`XLLM_ERROR_INVALID_ARGUMENT`. The safety reserve uses 3% of the context window,
rounded down and clamped to 8,000–32,000 tokens, across the full `uint64_t` range.
An unrepresentable prompt-plus-output usage total saturates at `UINT64_MAX`
with `bFillExactValid` still true. Neither usage addition nor the next-turn
increment may wrap into a lower pressure state.

Use `xllmSessionPreparePrefixCompaction` to select a safe cut, then build
an owned request with `xllmCompactionBuildRequest`. The request keeps pinned
messages, the previous checkpoint and all covered entries in their original
roles. The recent suffix stays outside the request. Custom text serialization
hooks cannot flatten opaque history.

A text handoff must meet the configured minimum and populate the headings
of the selected style. The default token and byte maxima are zero, which
disables those optional local checks. `xllmCompactionEvaluateSummary` reports
the text policy and section masks. A native Responses checkpoint uses the
opaque validation path instead.

For model responses, `xllmSessionCommitCompactResponse` validates completion,
rechecks the snapshot and compares the entire proposed window to the current
window before journaling. A non-saving candidate leaves history untouched.
Deferred soft work is scoped to this in-memory render generation. Explicit or
hard-limit attempts may still proceed. Hosts supplying their own text can
use `xllmSessionCommitCompaction` directly.

The evaluator is intentionally structural and deterministic. The workflow
layer owns model retries and richer task-specific checks; the session layer
owns the invariant that only a policy-compliant summary can advance the durable
compaction checkpoint.

## Durable message content

`xllmSessionSave()` writes an atomic JSON snapshot; the append journal is JSONL.
New snapshots and journal records use format version 7. Both paths retain every
message part in order: text, reasoning, inline image/audio/file bytes, image URL
references, metadata and native parts. Inline bytes use strict Base64, including
embedded NUL bytes; native JSON strings keep their original representation.
Whole-message native data and tool-result correlation IDs also survive recovery.
The `thinking_signature` native subtype emitted by `xllmMessageFromResponse()`
is an opaque signature string, so it is preserved without JSON validation.

A result reference carries the complete-source range or its base sequence,
the asset keys, sizes and SHA-256 values, and opaque delivery IDs for issued
or consumed work. The records and their message commit together. The session
never sends these fields to a provider or grants access to the files.

Recovery rejects other versions. Keep the source files for offline export.
Every complete journal record carries a checksum and a sequence number.
The assistant reply and its optional usage are committed in one record.
A verified journal prefix may have an incomplete tail. A file without a
single complete record is left intact for inspection.
Fields with the wrong type, embedded NUL in C-string fields, invalid
Base64/native JSON, unknown part kinds, or conflicting text and parts are parse
errors. Recovery never returns a partially decoded message as a successful
session.

File-ledger changes follow the same write-ahead contract as messages: a failed
journal append returns false and leaves the visible read/modified paths unchanged.
After the I/O failure is resolved, retrying the same path writes a real record
that survives recovery. Observation hooks cannot mutate this ledger recursively.

Recovery reads nonnegative JSON integers exactly, including unsigned values
above `INT64_MAX`. A present value of the wrong type, an integer that cannot fit
its destination, an invalid budget, or contradictory sequence metadata is a
parse error; only absent optional fields use defaults. Snapshot entries
have increasing positive sequence numbers, with gaps allowed. The next sequence
must follow all stored entries, and compaction/truncation watermarks precede it.

The final turn and journal sequence are usable without wrapping to zero. The
last message uses sequence `UINT64_MAX - 1`, leaving `UINT64_MAX` as the append
barrier. Compaction count and summary generation exhaustion return
`XLLM_ERROR_LIMIT` before writing or mutating state. Compaction and truncation
cannot re-enter from observation hooks. Compaction replay requires the next explicit generation.
