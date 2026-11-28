# Design and embedding

## RAM storage and the 5 ms budget

Live bids, asks, FIFO orders, and ID lookups are C++ objects in process memory.
`OrderBook::submit` and `cancel` contain no file access, database request, or
logging call. Incoming orders can be created directly in memory. CSV is an
optional initial data source, not a backing store used for every match.

The CLI loads and parses all input to `std::vector<Command>`, checks read errors,
and closes its input file before calling `matching::replay`. Replay creates the
book and reserves output space, then processes commands with a callback that
copies value records into RAM. Historical `BOOK` snapshots are also captured as
values, so later changes do not alter earlier snapshots. Only after replay
returns does the CLI format or write any output. This moves disk reads and console
or redirected file writes outside the matching phase.

Replay pre-reserves an upper bound on output rows: five per submit, one per cancel,
and twenty per depth request. A trade exhausts either its incoming order or a
resting maker, so at most twice the number of submitted orders can produce trade
rows across an initially empty replay. The conservative five-row allowance also
covers acceptance, rejection, and remaining-quantity events. No event-vector
growth is needed during replay. The book's STL nodes still allocate from memory.

The 5 ms default is a per-command p99 target for the measured workload. It is not
a timer, a batching interval, or a sleep. Commands are processed as soon as the
owner receives them. `--latency-target-ms 2` checks the original resume target.
Core, core-with-RAM-capture, and queue-inclusive latencies are reported separately,
alongside commands per second. A low p99 does not bound every possible request.

These are application-level I/O guarantees: memory is not pinned, so the OS can
still page under memory pressure. RAM state and buffered results disappear on
process failure before output. This version does not implement durable recovery.

## Core data flow

`OrderBook::submit` first validates the order and checks active-ID uniqueness.
It emits `ACCEPTED`, then iterates the best opposite-side level. Within that
level it takes the head of the FIFO list, fills the smaller remaining quantity,
and removes filled makers from both the list and ID index. Empty levels are
erased. Execution stops when incoming quantity reaches zero or the next price
does not satisfy a limit. Any remainder either rests or expires according to
order type and TIF.

An ID index location stores the side, price, and stable list iterator.
Cancellation locates the order through this index, finds its level, unlinks the
list node, and removes the ID. Lists preserve iterator validity when unrelated
orders are added or removed. `unordered_map` rehashing does not invalidate the
stored list iterators. The book is deliberately noncopyable and nonmovable so a
copied index can never refer to the original book's nodes.

## Complexity

Let P be the number of price levels, N active orders, K makers filled by one
incoming order, and L levels removed by that order.

| Operation | Expected cost |
| --- | --- |
| Best bid/ask | O(1) |
| ID lookup/duplicate check | Average O(1); hash worst case O(N) |
| Add noncrossing resting order | O(log P) plus allocation |
| Match | O(K + L) traversal/removal, plus residual insertion if needed; hash operations average O(1) |
| Cancel | O(log P) level lookup, average O(1) ID lookup, O(1) list unlink |
| Depth | O(number of orders scanned in requested levels) |
| Full ordered snapshot / invariant scan | O(N) expected |
| Queue push/pop | O(1) work under mutex; scheduler/mutex waiting is unbounded |

The current implementation does not cache aggregate quantities at each level;
depth is computed on request. Reserving the hash table reduces rehashing at the
expected book size but is not a capacity limit. There is no hard maximum order
count. Memory is bounded only for the ingress queue, which applies backpressure.

## Invariants and oracle

- Every active order occurs once in exactly one FIFO and once in the ID index.
- Each index location refers to the matching live order, side, and price.
- Active orders have positive quantity, valid side/price, LIMIT type, and GTC TIF.
- No empty price levels remain after a command completes.
- If both sides have liquidity, best bid is strictly lower than best ask.
- Equal-price time priority is preserved by tail insertion and head matching.

`check_invariants()` scans these properties and is excluded from timed matching.
The reference oracle stores orders in an unsorted vector and repeatedly scans
all active orders to choose the best maker, using earliest insertion to break
ties. It independently checks order legality and duplicates. The differential
test compares events and full final state after every command, so a matching
trade count alone cannot conceal incorrect maker choice or remaining quantity.

## Embed the core

```cpp
#include "matching/engine.hpp"
#include <vector>

int main() {
    using namespace matching;
    OrderBook book(20000); // Reserve ID capacity for the expected active count.
    std::vector<Event> captured;
    captured.reserve(16);
    const OrderBook::Sink events = [&](const Event& event) {
        captured.push_back(event); // RAM only; serialize after matching finishes.
    };
    book.submit({1, Side::Sell, OrderType::Limit, 10005, 10}, events);
    book.submit({2, Side::Buy, OrderType::Market, 0, 7, TimeInForce::IOC}, events);
    // Captures a trade with maker_id=1, price=10005, quantity=7.
    // Order 1 has 3 units left; order 2 does not rest.
    return book.check_invariants() ? 0 : 1;
}
```

Link the `matching_engine` CMake target, or compile your source together with
`src/engine.cpp` and add `include/` to your compiler's include path.
`submit` returns whether the order was accepted, even if it immediately expires
without a fill. `cancel` returns whether an active order was removed. Events
contain value copies and may be retained by the caller.

Callbacks run synchronously on the owning thread. A callback must not throw,
read, mutate, or recursively enter the book: a multi-fill command may be in
progress. Output, disk I/O, expensive analytics, or locking in a callback add
directly to request latency. In an integrated application, forward events to a
separate output component while defining explicit event backpressure behavior.
Allocation failure and callback exceptions do not provide rollback; treat them
as fatal to that engine instance. Input validation failures do preserve state.

## Concurrency and future profiling

The queue supports multiple submitting threads, while a single owner performs
all book operations. This serializes the book's execution order and avoids
locking each price level. A successful push establishes admission order under
the queue mutex; wall-clock timestamps do not override it. The queue is
nonblocking with respect to capacity (`false` for full/empty), but acquiring its
mutex can wait. The demonstrations retry with `yield()`; they are not a
hard-real-time scheduling policy.

The measured concurrent tail includes Windows scheduling and queue contention.
Useful next experiments are batch draining, per-producer SPSC rings, bounded
object pools, and controlled CPU affinity. Each changes fairness, memory
ownership, or backpressure tradeoffs and needs equivalent correctness tests and
fresh measurements. None of those optimizations is claimed by this version.
