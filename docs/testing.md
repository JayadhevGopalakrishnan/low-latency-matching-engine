# Testing the matching engine

## Run every correctness suite

From PowerShell at the project root:

```powershell
./scripts/build.ps1 -Task test
```

This compiles all five executables and runs six suites. It fails if any suite
fails, exits abnormally, exceeds its timeout, or cannot find its executable.
Detailed stdout, stderr, commands, durations, and exit codes are written to
`build/test-results.json`. Existing historical benchmark records are not changed.

To run again without rebuilding:

```powershell
python tests/run_tests.py --build-dir build
```

For the extended stress configuration:

```powershell
./scripts/build.ps1 -Task stress
# Or, after building:
python tests/run_tests.py --build-dir build --stress --report build/stress-results.json
```

Stress mode increases the new generated property stream from 100,000 to
1,600,000 commands and concurrent ingress from 57,000 to 285,000 messages.
The other deterministic cases run in both modes. Default timeout is 180 seconds
per suite; increase it explicitly on slower debug/instrumented builds:

```powershell
python tests/run_tests.py --build-dir build --stress --timeout 600
```

## What each file tests

| File | Checks |
| --- | --- |
| `tests/engine_tests.cpp` | Existing named edge cases, 100,000 oracle comparisons, deep books, RAM replay, concurrent submission |
| `tests/property_tests.cpp` | Exhaustive short traces, independent quantity/event accounting, oracle agreement, price/side/quantity transformations, full replay comparison |
| `tests/concurrency_tests.cpp` | Queue versus deque, full/empty stability, wraparound, competing producers, message integrity, sequence preservation, engine/reference agreement |
| `tests/test_support.hpp` | Assertions and independent field comparisons; does not use the engine's equality operators |
| `tests/reference_book.hpp` | Simple vector-based matching oracle with independent validation and maker selection |
| `tests/cli_tests.py` | Basic parser, business rejection, numeric overflow, file/stdin, seeded generator integration |
| `tests/cli_adversarial_tests.py` | Exact fixture output, empty input, extreme integers, recovery diagnostics, depth limits, deterministic large replay, end-to-end quantity accounting |
| `tests/benchmark_tests.py` | 5 ms and 2 ms budgets, metric ordering/finite values, computed throughput, JSON flags and gate exits, argument validation |
| `tests/fixtures/priority_and_residuals.csv` | Hand-written FIFO, price improvement, partial fill, IOC, market expiry, duplicate and cancellation scenario |
| `tests/fixtures/priority_and_residuals.expected.csv` | Exact expected event stream for the scenario, independent of runtime generation |
| `tests/run_tests.py` | One command to run all suites, apply timeouts, and save machine-readable results |

## Property checks

The exhaustive test covers all **20,736 length-four sequences** from a fixed
12-action alphabet, including opposing limits, same-ID orders, markets, IOC,
cancellations, zero quantity, and invalid prices. Shorter prefixes are checked
as each trace executes. This systematically explores command ordering; it does
not enumerate every price, quantity, ID, or possible market history.

Ten reproducible seeds drive an additional 100,000 commands. These streams mix
invalid enum values, very large IDs/prices/quantities, duplicates, market orders,
limits, IOC, and cancellation. The new audit compares every event and every
remaining order against the oracle. It also checks independently:

- A rejection leaves all existing order fields unchanged.
- Every trade selects the next eligible maker in price-time order and executes
  at that maker's price, with the smaller remaining quantity.
- An incoming accepted quantity equals fills plus resting or expired residual.
- Opposite-side resting volume decreases exactly by the traded quantity.
- Incoming-side volume accounts for acceptance, fills, and expiry independently.
- Cancellation removes exactly the cancelled order's remaining quantity.
- Filled makers disappear; partially filled makers retain exact remaining fields.
- Depth volume, order counts, truncation, and best bid/ask agree with the oracle.
- Internal index/list/uncrossed-book invariants hold after each command.

Three further 10,000-step paired runs apply transformations that should preserve
matching decisions: shifting every positive limit price, reflecting prices while
swapping BUY/SELL, and scaling every quantity by seven. Maker IDs, event order,
prices, quantities, and final live orders must transform accordingly. These tests
help detect asymmetric buy/sell logic and arithmetic errors independently of
the reference implementation.

A 20,000-command batch containing historical depth requests is compared row by
row against an independent incremental reference, including final book contents.
Repeated replay must produce the same final state, and invalid command enums
must be rejected. Failure messages include a seed/step or exhaustive case number
so the same executable deterministically reproduces the failure.

## Concurrent queue checks

The sequential model compares 100,000 push/pop operations with a `deque` across
capacities 1, 2, 3, 7, and 64. It checks FIFO, ring wraparound, rejection when full,
and that a failed pop does not alter the caller's output value.

The competing-producer configurations are `(producers, capacity)` = `(1,1)`,
`(2,3)`, `(4,1)`, `(4,7)`, and `(8,257)`. Each producer sends a repeating
submit/duplicate/cancel sequence using IDs isolated from other producers. The
consumer verifies exact sequence numbers, payload signatures, every order field,
and expected message counts. It processes commands through the book and compares
the complete event stream with the reference replay in observed admission order.
All accepted orders must be cancelled at the end. Capacity-one cases repeatedly
exercise backpressure. A 45-second per-configuration deadline and cleanup guard
prevent a broken queue from trapping the test indefinitely.

Cross-producer scheduling is intentionally not fixed. The tests require FIFO
within each producer and agreement with the actual serialized admission order;
they do not invent a global ordering based on thread creation times.

## CMake and instrumentation

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Native suites are always registered. Install/configure Python 3 before running
CMake to include the three Python suites. The Python runner also finds executables
under Visual Studio's `Release/` directory.

AddressSanitizer and UndefinedBehaviorSanitizer on a supported GCC/Clang toolchain:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DENABLE_SANITIZERS=ON
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure --timeout 180
```

ThreadSanitizer uses a separate Linux GCC/Clang build:

```sh
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DENABLE_THREAD_SANITIZER=ON
cmake --build build-tsan --target concurrency_tests --parallel
ctest --test-dir build-tsan -R concurrent_integrity --output-on-failure
```

The CMake options reject combining address and thread sanitizers. GitHub Actions
is configured for Linux/Windows correctness, Linux ASan/UBSan, and a separate
TSan concurrency job. Configured jobs are not a claim that they have already run
on GitHub. Local Windows validation uses GCC; TSan is not supported by this build
on Windows.

## Performance checks

Correctness tests do not fail because a busy machine misses a latency target.
Benchmark reporting tests verify that measured numbers and gate exit codes are
consistent. If the measured run misses a target, they expect the gate to fail;
they do not force a slow run to guarantee coverage of that outcome.
To explicitly measure and enforce your 5 ms p99 budget:

```powershell
./build/engine_bench.exe --latency-target-ms 5 --enforce-latency --enforce-ingress-latency --json build/performance-check.json
```

`--enforce-latency` covers core and RAM event capture; ingress has its own gate.
The report includes maximum latency, but these flags enforce p99. Neither a
passing test suite nor one benchmark establishes a hard maximum latency for all
future trading loads. The tests do not simulate exchange networking, durable
recovery, or real-world financial account settlement.
