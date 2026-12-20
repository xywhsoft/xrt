# Queue Bench

This directory contains the queue throughput, latency, and fairness gates for
the XRT 2 queue family. Both benchmarks build directly from `single/xrt.h` and
use the current queue, thread, atomic, wait, and time APIs.

Current entrypoint:

- `bench_queue_pointer.c`
- `bench_queue_latency.c`
- `bench_queue.h` (shared worker startup, timing, and cleanup)
- `../QUEUE_BENCH_20260728_XRT2.md`
- `../QUEUE_BENCH_20260324.md`
- `../QUEUE_BATCH_BENCH_20260325.md`
- `../QUEUE_BATCH_SWEEP_20260325.md`
- `../QUEUE_BENCH_SWEEP_20260325.md`
- `../QUEUE_LATENCY_20260325.md`
- `../QUEUE_LATENCY_SWEEP_20260325.md`
- `../QUEUE_LATENCY_PINNED_WINDOWS_20260325.md`

Current scope:

- `SPSC` steady-state item throughput
- `MPSC` multi-producer item throughput
- `MPMC` multi-producer/multi-consumer item throughput
- `MPSC` single-item vs batch compare
- `MPMC` single-item vs batch compare
- `MPSC` batch-size sweep under the default matrix
- `MPMC` batch-size sweep under the default matrix
- `MPSC` single-item vs batch latency compare
- `MPMC` single-item vs batch latency compare
- `MPMC` consumer fairness compare under the default matrix
- `MPSC` batch-size latency sweep under the default matrix
- `MPMC` batch-size latency/fairness sweep under the default matrix
- Windows diagnostic pinned latency sweep for scheduler-noise readback

## Interpreting measurements

The timer starts just before releasing all ready workers and stops after
joining them. It includes queue closure and draining. Thread creation and
batch buffer allocation happen before timing. Each consumer reports its
own count on exit. The runner checks the total after all workers finish.

Latency starts immediately before the successful push attempt and ends
after the matching pop. Batch operations share a timestamp per attempt.
On a partial push only the unpublished suffix receives a new timestamp.
Each message has its own sample slot. Missing timestamps, reversed times,
or a nonpositive run duration invalidate the run.

Compare revisions by rebuilding both with the same benchmark sources,
compiler options, and workload. Alternate their order and retain each
run. Smoke runs check execution and output only.

## Running locally

This lane is intentionally narrow for now:

- pointer queue only
- optimized builds
- throughput-oriented baselines plus targeted latency/fairness checks

For Windows local runs, use:

- `dev/bench/run_queue_bench_windows.ps1`
- `dev/bench/run_queue_latency_windows.ps1`
- `dev/bench/run_queue_latency_pinned_windows.ps1`
- `dev/bench/run_queue_latency_sweep_windows.ps1`
- `dev/bench/run_queue_bench_sweep_windows.ps1`
- `dev/bench/run_queue_batch_sweep_windows.ps1`
- `dev/bench/summarize_queue_latency_sweep_windows.ps1`
- `dev/bench/summarize_queue_bench_sweep_windows.ps1`
- `dev/bench/summarize_queue_batch_sweep_windows.ps1`

For Linux local runs, use:

- `dev/bench/run_queue_bench_linux.sh`
- `dev/bench/run_queue_latency_linux.sh`
- `dev/bench/run_queue_latency_sweep_linux.sh`
- `dev/bench/run_queue_bench_sweep_linux.sh`
- `dev/bench/run_queue_batch_sweep_linux.sh`
- `dev/bench/summarize_queue_latency_sweep_linux.sh`
- `dev/bench/summarize_queue_bench_sweep_linux.sh`
- `dev/bench/summarize_queue_batch_sweep_linux.sh`

Runner notes:

- queue bench runners now build per-run temporary binaries so different bench
  scripts can execute concurrently without fighting over a shared output path
- sweep summaries keep only the latest sample for each matrix key
- sweep summary keys now include `policy` and `cpu_pin`, so diagnostic pinned
  runs do not overwrite baseline rows when they share a directory
- report-grade throughput compares should still be collected serially per host
- queue runners honor `XBENCH_PIN_CPU` for diagnostic process pinning
- pinned queue runs are useful for scheduler debugging, but they can severely
  distort `MPMC` fairness and should not be mixed into baseline summaries

Historical baseline reports:

- `dev/bench/QUEUE_BENCH_20260324.md`
- `dev/bench/QUEUE_BATCH_BENCH_20260325.md`
- `dev/bench/QUEUE_BATCH_SWEEP_20260325.md`
- `dev/bench/QUEUE_BENCH_SWEEP_20260325.md`
- `dev/bench/QUEUE_LATENCY_20260325.md`
- `dev/bench/QUEUE_LATENCY_SWEEP_20260325.md`
- `dev/bench/QUEUE_LATENCY_PINNED_WINDOWS_20260325.md`

These reports were produced by the legacy tree and remain comparison evidence.
Do not treat them as XRT 2 results. A new dated report must come from a
controlled serial run on a documented host and compiler.

The following XRT 2 report predates the ready barrier and per-message
sample slots. Remeasure its revision with the current harness before
using its results for a performance comparison.

- `dev/bench/QUEUE_BENCH_20260728_XRT2.md`

Build contract:

- C11 optimized build
- `-Wall -Wextra -Werror`
- no network headers or network link libraries
- Linux runners retain `-pthread` because the queue benchmarks create threads
- Linux latency runners retain `-lm` for statistical calculations
