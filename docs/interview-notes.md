# Explaining the project in an interview

## A description that matches this implementation

> I built a C++ matching engine that keeps the live order book in system RAM.
> Buy and sell price levels use ordered maps, each price has a FIFO order list,
> and a hash index locates active orders. Orders match by price-time priority.
> The matching path does not read or update disk files for each trade. For the
> demo, I load the input first, process orders and capture results in memory,
> then print the results after matching. I use a 5 ms latency budget and measure
> both latency percentiles and orders processed per second.

Use the checked-in measurements in `benchmarks/RESULTS.md` when giving numbers.
The resume's original 2 ms budget can also be checked with
`engine_bench --latency-target-ms 2 --enforce-latency`.

## What “directly in system memory” means

An incoming order becomes a C++ `Order` object. If it rests, its price and quantity
are stored in the process's maps and lists. Matching reads and updates those
objects. It does not open an order file or query a database to decide each fill.
This removes synchronous storage access from application matching logic.

Reading a mock CSV once at startup is compatible with this design: the file is
closed before replay begins. Creating commands directly in memory needs no input
file at all. Saving a report after processing does not add disk work to the
measured matching phase, although it still takes time to produce the report.

## Latency and trading speed

- **Latency:** time for an individual command to finish. Queue-inclusive latency
  also includes waiting to enter the queue and waiting for the consumer.
- **Throughput:** number of commands processed per second. A command may create
  zero, one, or several trades, so commands per second is not trades per second.
- **5 ms target:** a ceiling to check, not a deliberate five-millisecond wait.
  The harness reports p50, p95, p99, and maximum separately. Queue waits and OS
  scheduling can still cause outliers even when matching data lives in RAM.

The benchmark includes a separate RAM-event-capture run so its cost is measured
instead of assuming that collecting results has zero overhead. It does not
perform console/file output inside the timed matching callback.

## Tradeoffs and follow-up questions

RAM avoids explicit per-order disk waits, but it has finite capacity and does not
provide crash recovery. The demo's complete command and result batches must fit
in memory. The STL implementation still allocates nodes for resting orders;
only the output buffer and ingress ring are reserved ahead of matching.

There is one writer per book, with a bounded queue for multiple producers. This
preserves a single execution order and uses backpressure when the queue fills.
The queue uses a mutex; this project does not claim a lock-free implementation.

The included vector reference also runs in RAM. Its comparison measures the
benefit of the book's data structures on the supplied workload. It is not a
disk-versus-RAM experiment and does not establish a historical speedup over a
disk-backed version. A performance target and a measured result are different;
quote the actual benchmark scope and observed values.
