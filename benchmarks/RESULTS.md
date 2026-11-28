# Local verification and benchmark results

Recorded on November 27, 2026 (Asia/Calcutta). The current RAM-capture Release run
is in [results/windows-ram-5ms.json](results/windows-ram-5ms.json). The earlier
2 ms record is preserved in [results/windows-gcc.json](results/windows-gcc.json).

## Environment and reproduction

- Windows NT 10.0.26300.0, 16 hardware threads reported by the C++ runtime.
- Processor identifier: AMD64 Family 25 Model 117 Stepping 2, AuthenticAMD.
- GCC 16.2.0, MSYS2 UCRT64, `-std=c++17 -O3 -DNDEBUG -pthread`.
- Standard desktop execution; no CPU pinning, scheduling isolation, or real-time tuning.
- No C++ dependencies beyond the standard library; Python integration tests use its standard library.

```powershell
./scripts/build.ps1 -Task all
```

The script saves its own current result to `build/benchmark.json`; it does not
overwrite the checked-in record. CMake and the GitHub-hosted Linux/MSVC/sanitizer
jobs are configured but were not executed locally on this machine.

## Current RAM processing run: 5 ms budget

All latency columns below are **microseconds**, not milliseconds.

| Scenario | Commands/sec | p50 us | p95 us | p99 us | Max us | Final active orders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Optimized mixed core | 2,992,064 | 0.20 | 0.60 | 1.20 | 685.40 | 17,000 |
| Vector reference, same commands | 38,419 | 25.20 | 48.70 | 75.90 | 2,958.50 | 17,000 |
| Core + RAM event capture | 2,025,081 | 0.30 | 0.80 | 1.50 | 1,290.90 | 17,000 |
| Four-producer limit ingress | 696,688 | 305.60 | 442.20 | 637.40 | 889.00 | 28,000 |

The RAM-capture scenario processed the same 40,000 mixed commands, recording
70,000 events in a reserved vector. It includes event-copy overhead and excludes
formatting, printing, and report writing. All three mixed-command final books
matched. The core, RAM-capture, and ingress p99 all passed the 5 ms budget in
this run. The event-capture scenario achieved about 2.03 million commands per
second. Capturing results has a measurable cost; the implementation does not
claim that adding result collection has zero overhead.

The CLI now also preloads and parses its batch, closes the file, matches in RAM,
and writes output after matching returns. The benchmark generates commands in
RAM directly and writes its JSON only after all scenarios finish. No artificial
5 ms delay or disk-backed per-order processing is used.

`--enforce-latency` now checks both core and RAM-event-capture p99 against the
configured budget. `--enforce-ingress-latency` separately checks ingress p99.
`--latency-target-ms 2` selects the original resume target; the default is 5 ms.

Measurements from different runs are not a controlled before/after comparison.
Both baseline and optimized throughput varied with machine load. Earlier ingress
outliers exceeded 5 ms as documented below, so this passing sample establishes
no universal maximum latency guarantee.

## Previous run: original 2 ms budget

All latency columns below are **microseconds**, not milliseconds.

| Scenario | Commands/sec | p50 us | p95 us | p99 us | Max us | Final active orders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Optimized mixed core | 4,548,814 | 0.10 | 0.30 | 0.40 | 278.80 | 17,000 |
| Vector reference, same commands | 52,736 | 17.70 | 32.70 | 41.80 | 329.00 | 17,000 |
| Four-producer limit ingress | 860,178 | 253.00 | 449.00 | 858.40 | 1,183.80 | 28,000 |

Both core books started with 12,000 resting orders and processed the same 40,000
commands. The core excludes queueing, parsing, event output, and initial seeding.
It uses an empty event sink. Aggregate throughput includes timing/sample overhead.
The final optimized and reference order snapshots matched exactly.

The vector reference is an intentionally simple correctness oracle with linear
scans; its lower throughput is not representative of a tuned production engine.
The measured throughput increase was 8,525.66% versus this specific baseline.
That comparison does not verify a historical 30% improvement over earlier work.

The concurrent workload used four producer threads, a 256-slot mutex-protected
ring, and one consumer. It added 16,000 noncrossing limits to 12,000 existing
orders. Its latencies include time waiting for queue capacity, mutex acquisition,
OS scheduling, and core processing. It does not use the mixed core command stream.

**Variability matters:** the first exploratory run with this queue implementation
reported core p99 0.40 us and concurrent ingress p99 6,345.60 us (6.35 ms), with
maximum ingress latency 11,553.90 us. The final run above was faster. Consequently,
the implementation demonstrates the core target on this workload and does not
establish a universal queue-inclusive sub-2 ms service guarantee. At the time of
this earlier record, `--enforce-latency` applied only to core p99.

These samples are short local runs, not a statistically controlled performance
study. Windows clock granularity is visible in the small core samples. Different
book distributions, large market sweeps, callbacks, contention, allocator state,
background load, and hardware can materially change the measurements.

## Correctness verification completed locally

- Current Release engine suite: 106,074 assertions passed.
- Five deterministic seeds, 100,000 commands: zero differences in acceptance,
  emitted events, or remaining priority-ordered orders against the independent oracle.
- Four concurrent producers, 16,000 submissions: no lost/duplicate IDs and preserved
  per-producer ordering; the resulting book passed its invariant scan.
- RAM replay passed snapshot ordering, 64-bit depth totals, and a 12,000-maker sweep.
- Seven Python CLI integration tests passed, including generated 20,000-command replay.
- Three benchmark integration tests passed, checking the 5 ms default, 2 ms
  override, invalid arguments, JSON verdicts, and matching gate exit codes.
- Annotated demo replay completed successfully.
- Before the RAM replay addition, a separate GCC `_GLIBCXX_DEBUG` build passed the
  original engine suite with iterator checking.

Sanitizers are configured in CI, but no local sanitizer result is claimed.
