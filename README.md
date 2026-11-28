# Low-Latency Financial Order Matching Engine

A working C++17 simulation of a single-instrument exchange order book. It matches
market and limit orders using **best price, then FIFO arrival order**, with integer
prices, partial fills, cancellation, depth snapshots, concurrent ingress, a CSV
demo, reproducible mock data, correctness tests, and measured benchmarks.

The live order book, ID index, incoming command batch, and captured results live
in **system RAM**. Matching performs no explicit file or console I/O. The default
latency budget is **5 ms**, following the interview description; the original
resume's 2 ms target is available through a benchmark option. These are latency
budgets, not delays inserted before trading.

## Process orders in memory

```text
Load input once --> RAM commands --> RAM order book + RAM results --> Print after matching
     disk/stdin           matching phase has no file/console I/O          output
```

The CSV demo has three separate phases: load and parse input, match the complete
batch in RAM, then format and print the results. The input file is closed before
matching starts. Results are held in a reserved memory buffer, so printing or
redirecting output to a file does not run inside an order's matching callback.
There is no disk-backed order table or per-trade file write.

The core remains suitable for live in-memory submissions through its API or the
concurrent queue. The CLI is a batch replay tool and waits for EOF before matching.
See [the interview explanation](docs/interview-notes.md) for how to describe the
design and distinguish latency from trading throughput.

## Run it on Windows

Requires a C++17 compiler (`g++` on PATH) and Python 3. No downloaded C++ libraries
or Python packages are needed. From this directory in PowerShell:

```powershell
./scripts/build.ps1 -Task all
```

This builds all five executables, runs correctness tests, prints a trading demo,
and saves a fresh benchmark report to `build/benchmark.json`.

```powershell
# Individual tasks (each rebuilds the executables)
./scripts/build.ps1 -Task test
./scripts/build.ps1 -Task stress
./scripts/build.ps1 -Task demo
./scripts/build.ps1 -Task benchmark

# Optional explicit tool paths
./scripts/build.ps1 -Task all -Compiler 'C:/msys64/ucrt64/bin/g++.exe' -Python 'python'

# Generate and replay 20,000 deterministic commands
python scripts/generate_orders.py --count 20000 --seed 42 --output build/orders.csv
./build/matching_cli.exe build/orders.csv

# Type a batch; Ctrl+Z then Enter ends stdin and starts matching on Windows
./build/matching_cli.exe
```

If script execution is restricted by local PowerShell policy, use the CMake
commands below in a terminal with your compiler configured. Windows GCC programs
also need their compiler's runtime DLL directory on PATH.

## CMake: Linux, macOS, or Windows

Requires CMake 3.16+ and a C++17 compiler. Python enables the CLI integration tests.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure --timeout 120
```

On Linux/macOS and single-configuration builds:

```sh
./build/matching_cli data/demo.csv
./build/engine_bench --json build/benchmark.json
./build/engine_bench --enforce-latency
./build/engine_bench --latency-target-ms 2 --enforce-latency
./build/engine_bench --latency-target-ms 5 --enforce-ingress-latency
```

Visual Studio's multi-configuration generator puts executables in `build/Release/`.
Use `build/Release/engine_bench.exe`, for example. The PowerShell build script uses
`build/*.exe` directly. `--enforce-latency` fails when either the core or the
core-with-RAM-event-capture p99 reaches the configured budget (5 ms by default).
`--enforce-ingress-latency` independently gates queue-inclusive p99 against the
same budget. The default benchmark only reports performance because shared
hardware is variable. Neither gate constrains every request's maximum latency.

## Trading rules

| Rule | Behavior |
| --- | --- |
| Instrument | One book per instance; all orders belong to that instrument |
| Prices | Positive signed 64-bit integer ticks; choose one tick size per book |
| Quantities | Positive unsigned 32-bit integers; depth uses 64-bit totals |
| Priority | Highest bid / lowest ask, then insertion order within a price |
| Trade price | Resting maker's price, including price improvement for aggressors |
| Limit GTC | Fills eligible makers; any residual rests at the limit price |
| Limit IOC | Fills eligible makers; residual expires immediately |
| Market | Sweeps available opposite liquidity; residual expires, never rests |
| Market price | Must be zero in the API and CSV format |
| IDs | Positive 64-bit integers, unique among active orders; reusable after closure |
| Cancel | Cancels all remaining quantity; unknown/inactive IDs are rejected |
| Invalid input | Rejected before matching; existing orders stay intact |
| Replace | Cancel then submit a new order; new arrival loses old time priority |

Market orders accept either TIF value and always expire their residual. There are
no account identities or self-trade prevention rules in this simulator.

## CLI protocol

The input is a deliberately small, unquoted CSV protocol; commands are uppercase.
All commands are loaded before execution; all output is emitted after execution.
Blank lines and lines starting with `#` are ignored. The exact header below is
optional. Whitespace around fields is allowed.

```csv
action,id,side,type,price,quantity,tif
NEW,1,SELL,LIMIT,10005,10,GTC
NEW,2,SELL,LIMIT,10005,20,GTC
NEW,3,BUY,LIMIT,10005,25,GTC
BOOK
CANCEL,2
NEW,4,BUY,MARKET,0,5,IOC
```

Order 3 trades 10 against order 1 and 15 against order 2, both at 10005. Five
units of order 2 remain until cancellation. Order 4 then expires on the empty book.

Output has the schema `event,order_id,maker_id,side,price,quantity,reason`.
`ACCEPTED` precedes an order's trades. `RESTING` and `EXPIRED` describe the
remaining quantity, if any. A fully filled incoming order needs no terminal event;
its trade quantities sum to the accepted quantity. Each `TRADE` is emitted once,
with the incoming ID and maker ID. `CANCELLED` reports the removed quantity.
`BOOK` emits up to ten levels per side as `LEVEL` rows; `order_id=0`, and
`maker_id` holds the number of orders at that level. An empty book emits no levels.
An unknown cancellation has `side=BUY` as an unused placeholder.

Diagnostics for malformed rows go to stderr; processing continues on following
rows. Exit codes: `0` parsed input (business-rule rejections may occur), `1` I/O
error, `2` malformed rows or usage. This makes parser failures distinct from
normal order rejections.

## Implementation

```text
4 producer threads --> bounded RAM FIFO queue --> one RAM book owner --> events
                                            |
                         bids: descending map<price, list<Order>>
                         asks: ascending  map<price, list<Order>>
                         IDs: unordered_map<id, list iterator + side + price>
```

The core uses STL ordered price levels and FIFO lists. A reserved hash index
locates orders directly, avoiding a full-book scan for duplicate detection,
lookup, and cancellation. Events go to an optional synchronous callback without
allocating an event vector in the engine. Snapshots are explicit, allocating
operations outside the measured matching path. The CLI uses `matching::replay`
to capture event and depth values in RAM and serialize them only after the batch.

The bounded ingress queue uses a short mutex critical section and preallocated
slots. Multiple producers can submit safely; the single consumer owns the book.
`try_push(false)` signals a full queue. The tests and benchmark retry with
`yield()` so no commands are silently dropped. Cross-producer order is FIFO by
successful queue admission, and each producer's order is preserved. This queue is
**not lock-free**. Do not call a book's methods concurrently, including snapshots;
send such requests to its owner or stop processing before inspection.

See [architecture and API notes](docs/architecture.md) for complexity, invariants,
and a minimal embedding example.

## Correctness and continuous testing

Run `./scripts/build.ps1 -Task test` for all six suites, or
`python tests/run_tests.py --build-dir build` after compiling. Results, commands,
durations, stdout, and stderr are saved to `build/test-results.json`; failed or
timed-out suites return a nonzero exit code. See [the testing guide](docs/testing.md)
for individual files, coverage, stress runs, and sanitizer commands.

The engine test executable runs explicit edge cases plus **100,000 generated
commands across five fixed seeds**. Each generated command is compared against
an independent vector-based oracle: return value, complete event stream, and all
remaining orders in priority order must match exactly. Internal invariants are
checked after every generated command. The requirement is zero mismatches;
the suite does not permit a 0.1% error allowance.

Tests also cover maker-price execution, both aggressor sides, partial fills,
multi-level sweeps, empty markets, IOC, invalid values/enums, duplicate IDs,
ID reuse, level removal, large integer prices/quantities, 12,000 active orders,
and a 4-producer, 16,000-order bounded-queue run. RAM replay tests cover snapshot
ordering, large depth totals, and a 12,000-maker sweep. Seven Python integration tests
exercise parsing, malformed input recovery, file/stdin handling, overflow
rejection, and deterministic generation/replay of 20,000 mock commands.
Three benchmark integration tests verify the 5 ms default, 2 ms override,
strict option parsing, and that gate exit codes match the actual measured JSON.

The additional property suite checks all 20,736 four-command sequences from a
12-action alphabet, another 100,000 generated commands with independent quantity
and event accounting, 30,000 paired price/side/quantity transformation steps,
and an independent 20,000-command RAM replay. The queue suite compares 100,000
operations with a deque and checks 57,000 concurrent submit/duplicate/cancel
messages across five producer/capacity configurations. Eight adversarial CLI
tests include exact CSV fixtures and a deterministic 30,000-order batch with
end-to-end volume accounting.

`-Task stress` increases the new generated stream to 1.6 million commands and
concurrent ingress to 285,000 messages. The matching implementation and timing
path do not change for these tests.

GitHub Actions is configured for GCC/Linux and MSVC/Windows correctness builds,
benchmark JSON artifacts, and a separate Linux AddressSanitizer/UBSan job.
An additional Linux ThreadSanitizer job checks the concurrent queue suite.
Performance thresholds are opt-in, not enforced on shared CI runners.

## Performance: what is actually measured

`engine_bench` starts the core scenarios with **12,000 active resting orders**
and runs 40,000 identical commands on both the optimized engine and the vector
reference: 50% limit submits, 25% market submits, 25% cancellations. It validates
their final states. Individual commands are timed with `steady_clock`; aggregate
throughput includes timer/sample overhead. Book seeding, CSV parsing, event
serialization, networking, and snapshots are excluded. The core runs with no sink.
A second optimized run captures events in a reserved RAM vector and reports its
latency and throughput separately, making event-capture overhead visible. Its
final book is also compared with the reference. No benchmark report is written
until all matching measurements have completed.

The concurrent scenario has four producers, a 256-slot queue, and a single
consumer. It submits another 16,000 noncrossing limits on top of 12,000 active
orders. Latency starts before enqueue retries and ends after matching, including
backpressure and thread scheduling. It exercises concurrent ingestion and has a
different workload from the mixed core scenario.

Local measurements, including the current 5 ms configuration and the earlier
2 ms configuration, are recorded in [the benchmark report](benchmarks/RESULTS.md).
Queue-inclusive latency has varied across runs; an earlier run reached p99
6.35 ms. Keeping state in RAM avoids explicit storage waits but does not remove
OS scheduling or queue contention. Use the measurements as a reproducible
starting point for profiling, not a universal latency guarantee.

The vector oracle is an intentionally simple baseline, not a previous production
version. The reported speedup only compares these two implementations on this
workload. It does not establish the resume's historical 30% throughput claim.
Worst-case sweeps can fill arbitrarily many resting orders; p99 for this workload
does not bound all requests. Allocator behavior, timer resolution, OS scheduling,
and hardware affect the results.

## Project map and scope

```text
include/matching/       Core API, bounded concurrent queue, and RAM batch replay
src/                   Matching implementation and CSV CLI
tests/                 Edge cases, independent oracle, differential/concurrency/CLI tests
benchmarks/            Harness and measured local results
scripts/               Windows build runner and seeded mock-data generator
data/demo.csv          Small annotated trading session
docs/architecture.md   Design, complexity, invariants, embedding example
docs/interview-notes.md In-memory design, 5 ms budget, and explanation for interviews
docs/testing.md         Test commands, coverage, stress mode, and instrumentation
.github/workflows/     Continuous correctness/sanitizer testing and benchmark artifacts
```

This is an in-memory educational matching engine. There is no exchange
connectivity, order authentication, risk checking, persistent journal, recovery,
multi-instrument routing, or financial account settlement. Memory allocation
still occurs for resting orders and new price levels; this is not an allocation-free
engine. The batch command and result buffers consume memory proportional to the
replay size and are not durable storage. A throwing event sink or allocation failure is a fail-stop condition;
the engine does not promise transactional rollback. An event sink must not throw
or re-enter the book. The included CLI captures value records in a reserved RAM
buffer during matching; it prints them after matching returns.

