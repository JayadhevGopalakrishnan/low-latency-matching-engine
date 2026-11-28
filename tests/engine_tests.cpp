#include "matching/bounded_queue.hpp"
#include "matching/engine.hpp"
#include "matching/replay.hpp"
#include "reference_book.hpp"

#include <atomic>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

using namespace matching;
namespace {
std::size_t assertions = 0;
#define CHECK(...) do { ++assertions; if (!(__VA_ARGS__)) throw std::runtime_error( \
    std::string(__func__) + ":" + std::to_string(__LINE__) + " failed: " + #__VA_ARGS__); } while (false)
Order limit(OrderId id, Side side, Price price, Quantity qty = 10, TimeInForce tif = TimeInForce::GTC) {
    return {id, side, OrderType::Limit, price, qty, tif};
}
Order market(OrderId id, Side side, Quantity qty) { return {id, side, OrderType::Market, 0, qty}; }
struct Recorder {
    std::vector<Event> events;
    OrderBook::Sink sink = [this](const Event& e) { events.push_back(e); };
    std::vector<Event> trades() const {
        std::vector<Event> result;
        for (const auto& e : events) if (e.type == EventType::Trade) result.push_back(e);
        return result;
    }
};
void price_time_and_partial_fills() {
    OrderBook book;
    Recorder r;
    CHECK(book.submit(limit(1, Side::Sell, 101, 5)));
    CHECK(book.submit(limit(2, Side::Sell, 100, 3)));
    CHECK(book.submit(limit(3, Side::Sell, 100, 4)));
    CHECK(book.submit(limit(4, Side::Buy, 101, 9), r.sink));
    const auto trades = r.trades();
    CHECK(trades.size() == 3);
    CHECK(trades[0] == Event{EventType::Trade, 4, 2, Side::Buy, 100, 3});
    CHECK(trades[1] == Event{EventType::Trade, 4, 3, Side::Buy, 100, 4});
    CHECK(trades[2] == Event{EventType::Trade, 4, 1, Side::Buy, 101, 2});
    CHECK(book.find(1)->quantity == 3);
    CHECK(!book.find(4));
    CHECK(book.size() == 1 && book.best_ask() == 101 && !book.best_bid());
    CHECK(book.check_invariants());

    // Symmetric sell aggressor: highest bid first, then FIFO.
    OrderBook bids;
    Recorder s;
    bids.submit(limit(10, Side::Buy, 99, 2));
    bids.submit(limit(11, Side::Buy, 100, 3));
    bids.submit(limit(12, Side::Buy, 100, 4));
    bids.submit(market(13, Side::Sell, 8), s.sink);
    const auto sell_trades = s.trades();
    CHECK(sell_trades.size() == 3);
    CHECK(sell_trades[0].maker_id == 11 && sell_trades[1].maker_id == 12 && sell_trades[2].maker_id == 10);
    CHECK(bids.find(10)->quantity == 1);
    CHECK(bids.check_invariants());
}
void market_ioc_and_residuals() {
    OrderBook book;
    Recorder r;
    CHECK(book.submit(market(1, Side::Buy, 7), r.sink));
    CHECK(book.size() == 0 && r.events.back().type == EventType::Expired && r.events.back().quantity == 7);
    book.submit(limit(2, Side::Sell, 100, 3));
    book.submit(limit(3, Side::Sell, 102, 8));
    book.submit(limit(4, Side::Buy, 101, 9, TimeInForce::IOC), r.sink);
    CHECK(r.events.back().type == EventType::Expired && r.events.back().quantity == 6);
    CHECK(!book.find(4) && book.best_ask() == 102);
    book.submit(limit(5, Side::Buy, 102, 10), r.sink);
    CHECK(book.find(5)->quantity == 2 && book.best_bid() == 102 && !book.best_ask());
    book.submit(market(6, Side::Sell, 5), r.sink);
    CHECK(r.events.back().type == EventType::Expired && r.events.back().quantity == 3);
    CHECK(book.size() == 0 && book.check_invariants());
}
void validation_cancellation_and_depth() {
    OrderBook book;
    Recorder r;
    book.submit(limit(1, Side::Buy, 99, 4));
    book.submit(limit(2, Side::Buy, 99, 6));
    book.submit(limit(3, Side::Buy, 98, 1));
    book.submit(limit(4, Side::Sell, 101, 2));
    auto before = book.orders();
    CHECK(!book.submit(limit(1, Side::Sell, 90, 100), r.sink));
    CHECK(r.events.back().reason == RejectReason::DuplicateId && book.orders() == before);
    std::vector<Order> invalid_orders{
        limit(0, Side::Buy, 100), limit(5, Side::Buy, 0), limit(5, Side::Buy, -1),
        limit(5, Side::Buy, 100, 0), {5, Side::Buy, OrderType::Market, 1, 10},
        {5, static_cast<Side>(7), OrderType::Limit, 100, 10},
        {5, Side::Buy, static_cast<OrderType>(7), 100, 10},
        {5, Side::Buy, OrderType::Limit, 100, 10, static_cast<TimeInForce>(7)}};
    for (const auto& order : invalid_orders) {
        CHECK(!book.submit(order, r.sink));
        CHECK(r.events.back().reason == RejectReason::InvalidOrder && book.orders() == before);
    }
    CHECK(!book.cancel(999, r.sink) && book.orders() == before);
    const auto depth = book.depth(1);
    CHECK(depth.size() == 2 && depth[0].price == 99 && depth[0].quantity == 10 && depth[0].orders == 2);
    CHECK(depth[1].side == Side::Sell && depth[1].price == 101);
    CHECK(book.depth(0).empty());
    CHECK(book.cancel(1, r.sink)); // Head unlink preserves remaining FIFO.
    CHECK(book.cancel(3) && book.cancel(4)); // Last order removes its price level.
    CHECK(!book.best_ask() && book.best_bid() == 99 && book.size() == 1);
    CHECK(book.submit(limit(1, Side::Buy, 99, 3))); // IDs may be reused once inactive.
    r.events.clear();
    book.submit(market(8, Side::Sell, 8), r.sink);
    CHECK(r.trades()[0].maker_id == 2 && r.trades()[1].maker_id == 1);
    CHECK(book.find(1)->quantity == 1 && book.check_invariants());
}
void large_values_and_deep_book() {
    OrderBook book;
    const auto max_qty = std::numeric_limits<Quantity>::max();
    const auto max_price = std::numeric_limits<Price>::max();
    book.submit(limit(1, Side::Sell, max_price, max_qty));
    book.submit(limit(2, Side::Sell, max_price, max_qty));
    CHECK(book.depth()[0].quantity == std::uint64_t{max_qty} * 2);
    book.submit(limit(3, Side::Buy, max_price, max_qty));
    CHECK(!book.find(1) && book.find(2)->quantity == max_qty);
    book.cancel(2);
    for (OrderId id = 1; id <= 12000; ++id) book.submit(limit(id, Side::Buy, 100 - static_cast<Price>(id % 50)));
    CHECK(book.size() == 12000 && book.check_invariants());
    for (OrderId id = 1; id <= 12000; id += 2) CHECK(book.cancel(id));
    CHECK(book.size() == 6000 && book.check_invariants());
    book.submit(market(12001, Side::Sell, 60000));
    CHECK(book.size() == 0 && book.check_invariants());
}
void randomized_differential() {
    constexpr std::size_t seeds = 5, steps = 20000;
    for (std::uint32_t seed = 1; seed <= seeds; ++seed) {
        std::mt19937 random(seed);
        OrderBook book;
        matching::test::ReferenceBook oracle;
        Recorder actual, expected;
        for (std::size_t step = 0; step < steps; ++step) {
            actual.events.clear(); expected.events.clear();
            const OrderId id = random() % 128;
            bool a, b;
            if (random() % 5 == 0) {
                a = book.cancel(id, actual.sink); b = oracle.cancel(id, expected.sink);
            } else {
                Order order = limit(id, random() % 2 == 0 ? Side::Buy : Side::Sell,
                    95 + static_cast<Price>(random() % 11), static_cast<Quantity>(random() % 30),
                    random() % 4 == 0 ? TimeInForce::IOC : TimeInForce::GTC);
                if (random() % 4 == 0) { order.type = OrderType::Market; order.price = 0; }
                if (random() % 40 == 0) order.price = -1;
                a = book.submit(order, actual.sink); b = oracle.submit(order, expected.sink);
            }
            if (a != b || actual.events != expected.events || book.orders() != oracle.orders())
                throw std::runtime_error("Differential mismatch seed=" + std::to_string(seed) + " step=" + std::to_string(step));
            CHECK(book.check_invariants());
        }
    }
    std::cout << "PASS 100000 generated commands: every event and remaining order matches vector oracle\n";
}
void ram_replay() {
    using CT = CommandType;
    const auto max_qty = std::numeric_limits<Quantity>::max();
    const std::vector<Command> commands{
        {CT::Submit, limit(1, Side::Sell, 100, max_qty)},
        {CT::Submit, limit(2, Side::Sell, 100, max_qty)},
        {CT::Snapshot, {}},
        {CT::Submit, market(3, Side::Buy, 7)},
        {CT::Cancel, limit(2, Side::Buy, 1)},
        {CT::Snapshot, {}}
    };
    const auto result = replay(commands);
    CHECK(result.rows.size() == 9);
    CHECK(std::string(result.rows[4].type) == "LEVEL");
    CHECK(result.rows[4].quantity == std::uint64_t{max_qty} * 2 && result.rows[4].maker_id == 2);
    CHECK(std::string(result.rows[6].type) == "TRADE" && result.rows[6].maker_id == 1);
    CHECK(std::string(result.rows[7].type) == "CANCELLED" && result.rows[7].order_id == 2);
    CHECK(result.rows.back().quantity == max_qty - 7);
    CHECK(result.final_orders.size() == 1 && result.final_orders[0].quantity == max_qty - 7);
    CHECK(replay({}).rows.empty());
    std::vector<Command> sweep;
    for (OrderId id = 1; id <= 12000; ++id)
        sweep.push_back({CT::Submit, limit(id, Side::Sell, 100, 1)});
    sweep.push_back({CT::Submit, market(12001, Side::Buy, 12001)});
    const auto swept = replay(sweep);
    CHECK(swept.final_orders.empty() && swept.rows.size() == 36002);
    CHECK(std::string(swept.rows.back().type) == "EXPIRED" && swept.rows.back().quantity == 1);
    std::cout << "PASS RAM replay: captured snapshots, 64-bit depth, and 12000-maker sweep\n";
}
void concurrent_ingress() {
    bool threw = false;
    try { BoundedQueue<Order> invalid(0); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    BoundedQueue<Order> single(1);
    Order item;
    CHECK(!single.try_pop(item));
    CHECK(single.try_push(limit(1, Side::Buy, 100)));
    CHECK(!single.try_push(limit(2, Side::Buy, 100)));
    CHECK(single.try_pop(item) && item.id == 1);
    CHECK(single.try_push(limit(2, Side::Buy, 100)) && single.try_pop(item) && item.id == 2);

    constexpr std::size_t producers = 4, per_producer = 4000, total = producers * per_producer;
    BoundedQueue<Order> queue(64);
    std::vector<std::thread> threads;
    std::atomic<bool> start{false};
    for (std::size_t p = 0; p < producers; ++p) {
        threads.emplace_back([&, p] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (std::size_t i = 0; i < per_producer; ++i) {
                const auto order = limit(p * per_producer + i + 1, Side::Buy, 100);
                while (!queue.try_push(order)) std::this_thread::yield();
            }
        });
    }
    OrderBook book(total);
    std::vector<bool> seen(total + 1, false);
    std::vector<OrderId> last(producers, 0);
    bool correct = true;
    start.store(true, std::memory_order_release);
    for (std::size_t count = 0; count < total;) {
        if (!queue.try_pop(item)) { std::this_thread::yield(); continue; }
        const auto p = static_cast<std::size_t>((item.id - 1) / per_producer);
        correct = correct && item.id > last[p] && !seen[item.id] && book.submit(item);
        seen[item.id] = true; last[p] = item.id; ++count;
    }
    for (auto& thread : threads) thread.join();
    CHECK(correct && book.size() == total && book.check_invariants());
    CHECK(!queue.try_pop(item));
    std::cout << "PASS 4 concurrent producers: 16000 orders, bounded backpressure, no loss/duplication\n";
}
}
int main() {
    try {
        price_time_and_partial_fills();
        market_ioc_and_residuals();
        validation_cancellation_and_depth();
        large_values_and_deep_book();
        randomized_differential();
        ram_replay();
        concurrent_ingress();
        std::cout << "PASS all engine tests (" << assertions << " assertions)\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
