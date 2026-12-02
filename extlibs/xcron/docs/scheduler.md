# APP-driven UTC scheduler

Select `XCRON_MODULE_XCRON_SCHEDULER` for modular or single-header use. Create
one scheduler with a fixed capacity and an explicit five- or six-field dialect.
Registration compiles the string, computes the first occurrence strictly after
the current wall time and returns an opaque job ID. Remove a job using its
original ID. A removed ID cannot affect a replacement that reuses its slot.
The APP keeps the context alive until removal or destruction.

One APP thread owns create, add, remove, poll, wait and destroy. It receives
callbacks inline with their original context. A callback can set an APP flag
or submit work to a pool. Calls on the same scheduler that mutate or drive it
must wait until the callback returns. Another thread can call Wake while the
scheduler is live. Join such callers before destroying the scheduler.

Poll checks the earliest job immediately. Wait parks through XRT's reusable
event waiter until a job may be due, the timeout expires, or an explicit wake
arrives. The waiter gets the earlier of the caller's monotonic timeout and the
next UTC occurrence. The occurrence uses the fractional part of the same
wall sample, carried through to the native monotonic timer where available.
On an occurrence timer wake the scheduler checks wall time again. If the
caller timeout came before the projected occurrence, Wait returns TIMEOUT
even when the thread resumes after both deadlines. The next drive can
dispatch the pending job. If the thread pauses before arming and the
occurrence was projected at or before the caller timeout, Wait checks UTC
again. It dispatches the occurrence if due and otherwise returns TIMEOUT.
If the monotonic clock fails after the timer
returns, Wait reports an error, keeps the occurrence pending and
preserves the caller's output. An explicit wake returns WOKEN so the caller
can apply APP changes or drive again. A pending wake also takes priority
if the caller deadline expires before the timer is armed. With a zero
timeout, Wait dispatches
due jobs and otherwise returns TIMEOUT. Poll and Wait on an empty scheduler
do not read UTC. An empty scheduler can wait indefinitely on its Wake event
without creating a timer waiter. A finite empty wait still uses the monotonic
caller timeout.

Each drive samples UTC wall time once per dispatch wave. Each due job invokes
its callback once. Its next deadline follows the original expression strictly
after the sampled time, even if several occurrences elapsed during an APP
pause. A backward clock change keeps already advanced deadlines. If the wall
clock steps forward during a monotonic wait, signal Wake from the APP's system
time-change or resume handler to bring the check forward.

The heap preserves registration order for equal deadlines. An idle Poll reads
one wall timestamp and inspects the heap minimum. Registration and removal
use logarithmic heap updates. Storage is allocated during
creation. A pending wake is consumed before the first initialization of
the reusable timer waiter. If initialization fails while a wake arrives,
the next Wait can consume that wake.
The dispatched APP callback controls execution cost.

Dispatch reuses a successful next-time calculation for adjacent due jobs
with equal compiled rule masks and day-star flags in the same wave.
Each job advances its own deadline and invokes its callback with its own
context. When the whole heap is in registration order, all jobs are due at
the same time, and at most two rules agree on the next time, the scheduler
advances the wave in place. Later waves reuse that order and check each
rule's next time once. Adding or removing a job, or a divergence between
the next times, invalidates the saved order. The wave uses the same heap
storage and allocates no additional per-job state.

See [the two drive paths](../examples/scheduler/main.c),
[APP-owned worker dispatch](../examples/executor/main.c), and
[configuration reload](../examples/service_checkpoint/main.c).

The scheduler benchmark uses one every-second UTC job and an equivalent
one-second deadline loop built directly with XRT EventWaiter. The direct
loop computes its next second arithmetically. Both workloads discard their
first wake and measure process CPU and callback lateness from the scheduled
deadline. The idle poll reference reads the wall clock once per iteration.

```sh
python tools/measure_performance.py --config extlibs/xcron/config/performance_profiles.json --profiles xcron_scheduler
```

The multi-job profile uses either 64 every-second jobs and 960 dormant jobs,
or 1,024 every-second jobs. Each mode checks exact callback counts and
registration order. A missing or extra wave fails the run. The direct
EventWaiter reference already knows the due cohort and calls the same
callbacks. It has no cron calendar or dormant-job index to maintain.

The `waiter` mode uses the relative integer-millisecond XRT API.
The `waiter-precise` mode reads the fractional UTC sample and supplies
the same kind of absolute monotonic deadline as Scheduler Wait. The
precise control calls the due callbacks directly. Use it to compare
dispatch spans under matched deadline precision. The `poll` mode uses
that same precise host waiter, then calls Scheduler Poll to dispatch
the due jobs. This measures a host-paced nonblocking scheduler drive.

Each path discards the first wave. The report records first and last
callback lateness against the scheduled UTC second using the native wall
clock. It identifies `precise-filetime` or the older `filetime` fallback
on Windows, and `clock-realtime` on Linux. The monotonic span from the
first to last callback measures dispatch within the wave. Process CPU
includes waiting and callback dispatch. P99 and P99.9 are the largest
observation in each standard eight-wave sample.

Set XBENCH_PIN_CPU to one available logical CPU for the controlled profile.
The benchmark verifies the resulting mask. Running without the variable
inherits the parent affinity, which also allows CI smoke execution.

```sh
XBENCH_PIN_CPU=4 python tools/measure_performance.py \
  --config extlibs/xcron/config/performance_profiles.json \
  --profiles xcron_scheduler_cohort --report out/xcron-cohort.json
```

The same benchmark executable accepts up to 8,192 measured waves. The
`--samples` option emits first callback lateness, last callback lateness
and monotonic dispatch span in that order, all in nanoseconds.
The raw values are printed after timing ends. The benchmark still emits
the standard quantiles. Five runs of 256 waves per configuration give
1,280 observations for pooled P99.9. Use 8,192 waves per process for
more observations in each process's P99.9 tail. Record the operating
environment and CPU affinity with the results.

```sh
XBENCH_PIN_CPU=4 ./xcron_cohort_1024_wait cohort 256 1024 0 wait --samples
XBENCH_PIN_CPU=4 ./xcron_cohort_1024_waiter cohort 256 1024 0 waiter --samples
XBENCH_PIN_CPU=4 ./xcron_cohort_1024_waiter cohort 256 1024 0 waiter-precise --samples
XBENCH_PIN_CPU=4 ./xcron_cohort_1024_wait cohort 256 1024 0 poll --samples
```

Run the matched-precision campaign on the machine being measured. Use
a logical CPU available to the process and gather the report on each
host separately. The following builds the ordinary cohort executable,
then measures both drives through that same binary.

```sh
python tools/measure_performance.py --compiler gcc \
  --config extlibs/xcron/config/performance_profiles.json \
  --profiles xcron_scheduler_cohort --smoke --warmups 0 --repeats 1 \
  --report out/xcron-cohort-build.json
python extlibs/xcron/bench/run_scheduler_cohorts.py \
  out/performance/gnu/native/xcron/xcron_cohort_1024_wait \
  --cpu 4 --report out/xcron-matched-cohorts.jsonl
```

On Windows use the same executable path with an `.exe` suffix. Keep
the build report and executable with the run. The runner alternates
Scheduler Wait and the precise direct waiter over both job mixes.
Add `--include-poll` to measure all three drives. The runner rotates their
order and records the selected drives in the journal. It saves each
verified process immediately, including raw wave readings,
count, affinity and benchmark binary identity. Its summaries report pooled
P50/P95/P99/P99.9 and variation across per-process P99 and P99.9 values.
The default is five 256-wave processes per drive and job mix.
Use `--waves 8192` for the longer campaign or `--waves 2 --repeats 1`
to verify that the executable and runner work together. Use
`--active-tasks 64` or `--active-tasks 1024` to measure one job mix in
its own journal. Use an independent native Linux run for acceptance.

Add `--continue-on-failure` to collect the full campaign after an
individual trial exits unsuccessfully, times out, or produces invalid
samples. The journal records each failure with its job mix, drive and
repeat number. An arm receives a series summary only after every
scheduled repetition for that arm has verified samples. A campaign
with any failed trial ends with a failed record and a nonzero exit.
Launch errors and interruptions end the campaign immediately.

The Service extensions workflow exposes the same full campaign through its
`xcron_cohorts` workflow-dispatch input. It preserves the native Ubuntu
benchmark, build report, CPU description and raw latency journal. A second
run uses the same CPU and job mixes to record wait phases for two 64-wave
processes per drive. The diagnostic executable and journal are preserved
with the ordinary latency evidence.

The separate wait-phase benchmark samples the wall and monotonic clocks on
entry to and return from XRT EventWaiter. It also prints the actual waiter
backend. The numeric backend values follow `xeventwaiterbackend` in
[the XRT header](../../../include/xrt/event_waiter.h). Timing samples are
printed after the measured interval.

Build from the repository root. With GCC on Windows, omit `-pthread` and
`-lm` and use an `.exe` suffix on the output file.

```sh
gcc -O2 -std=c11 -I. -Iinclude -Iextlibs/xcron/include -pthread \
  extlibs/xcron/bench/bench_scheduler_wait_phase.c -o out/xcron-wait-phase -lm
XBENCH_PIN_CPU=4 ./out/xcron-wait-phase cohort 32 1024 0 wait --samples
XBENCH_PIN_CPU=4 ./out/xcron-wait-phase cohort 32 1024 0 waiter --samples
XBENCH_PIN_CPU=4 ./out/xcron-wait-phase cohort 32 1024 0 waiter-precise --samples
```

Each `phase_N_ns` row gives the number of wait calls in the wave,
followed by five nanosecond fields. They are the last call's requested
budget from observed entry, wall lateness on entry and return, elapsed
time from return to the first callback, and elapsed time in the last
wait. The integer waiter supplies a relative request. The scheduler
and precise waiter supply absolute monotonic deadlines. The observer subtracts the entry
timestamp from that deadline to compute the budget. A zero-call wave emits
zeros in the other fields. Run the same Python cohort driver with this
diagnostic executable and `--require-wait-phases` to require captured wait
calls and retain `wait_phases_ns` and `waiter_backend` in each verified run.
The `wait_metrics` series field reports pooled quantiles and per-process
P99/P99.9 repeatability for final waiter return lateness and the monotonic
interval from that return to the first callback. It reports how many waves
from each process entered the summary. Waves without a measured wait are
excluded from these two measures and still count in callback lateness.
The phase tuple uses the same field order as the raw output. Use the
ordinary cohort executable to measure release tails.
