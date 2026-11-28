#include "matching/bounded_queue.hpp"
#include "matching/replay.hpp"
#include "reference_book.hpp"
#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <iostream>
#include <random>
#include <thread>

using namespace matching;
using namespace matching::testing;
namespace {
void queue_model() {
    for (std::size_t capacity : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{7}, std::size_t{64}}) {
        context = "queue model capacity=" + std::to_string(capacity);
        BoundedQueue<std::uint64_t> queue(capacity);
        std::deque<std::uint64_t> model;
        std::mt19937 rng(12345);
        for (std::uint64_t step = 1; step <= 20000; ++step) {
            if (rng() % 2 == 0) {
                const bool expected = model.size() < capacity;
                REQUIRE(queue.try_push(step) == expected);
                if (expected) model.push_back(step);
            } else {
                std::uint64_t item = 999999;
                const bool expected = !model.empty();
                REQUIRE(queue.try_pop(item) == expected);
                if (expected) { REQUIRE(item == model.front()); model.pop_front(); }
                else REQUIRE(item == 999999); // Failed pop must leave caller's message alone.
            }
        }
        std::uint64_t item = 0;
        while (!model.empty()) {
            REQUIRE(queue.try_pop(item) && item == model.front()); model.pop_front();
        }
        REQUIRE(!queue.try_pop(item));
    }
    std::cout << "PASS 100000 queue operations versus deque: wraparound, full/empty, FIFO, failed-op stability\n";
}
struct Packet {
    std::size_t producer{}, sequence{};
    std::uint64_t signature{};
    Command command;
};
Packet packet(std::size_t producer, std::size_t sequence) {
    const auto id = static_cast<OrderId>(producer * 1000000 + sequence / 3 + 1);
    const auto side = producer % 2 == 0 ? Side::Buy : Side::Sell;
    const auto kind = sequence % 3 == 2 ? CommandType::Cancel : CommandType::Submit;
    return {producer, sequence, 0x9e3779b97f4a7c15ULL ^ (static_cast<std::uint64_t>(producer) << 32U) ^ sequence,
            {kind, limit(id, side, side == Side::Buy ? 99 : 101,
                         sequence % 3 == 0 ? Quantity{3} : Quantity{7})}};
}
struct ThreadGroup {
    std::atomic<bool>& stop;
    std::vector<std::thread> threads;
    ~ThreadGroup() {
        stop.store(true, std::memory_order_relaxed);
        for (auto& thread : threads) if (thread.joinable()) thread.join();
    }
};
void producers(std::size_t producer_count, std::size_t capacity, std::size_t count) {
    context = "concurrent producers=" + std::to_string(producer_count) + " capacity=" +
              std::to_string(capacity) + " messages/producer=" + std::to_string(count);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    BoundedQueue<Packet> queue(capacity);
    std::atomic<bool> start{false}, stop{false};
    ThreadGroup group{stop, {}};
    for (std::size_t p = 0; p < producer_count; ++p) {
        group.threads.emplace_back([&, p] {
            while (!start.load(std::memory_order_acquire)) {
                if (stop.load(std::memory_order_relaxed)) return;
                std::this_thread::yield();
            }
            for (std::size_t i = 0; i < count; ++i) {
                const auto message = packet(p, i);
                while (!queue.try_push(message)) {
                    if (stop.load(std::memory_order_relaxed)) return;
                    std::this_thread::yield();
                }
                if (i % 31 == 0) std::this_thread::yield();
            }
        });
    }
    std::vector<Packet> admitted;
    admitted.reserve(producer_count * count);
    std::vector<std::size_t> next(producer_count, 0);
    std::vector<Event> actual;
    actual.reserve(producer_count * count * 2);
    OrderBook book(8);
    const OrderBook::Sink sink = [&](const Event& e) { actual.push_back(e); };
    start.store(true, std::memory_order_release);
    while (admitted.size() < producer_count * count) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        Packet message;
        if (!queue.try_pop(message)) { std::this_thread::yield(); continue; }
        REQUIRE(message.producer < producer_count);
        REQUIRE(message.sequence == next[message.producer]++);
        const auto expected = packet(message.producer, message.sequence);
        REQUIRE(message.signature == expected.signature);
        REQUIRE(message.command.type == expected.command.type);
        REQUIRE(fields(message.command.order) == fields(expected.command.order));
        if (message.command.type == CommandType::Submit) book.submit(message.command.order, sink);
        else book.cancel(message.command.order.id, sink);
        admitted.push_back(message);
    }
    for (auto& thread : group.threads) thread.join();
    Packet extra;
    REQUIRE(!queue.try_pop(extra));
    for (const auto sequence : next) REQUIRE(sequence == count);
    test::ReferenceBook reference;
    std::vector<Event> expected;
    const OrderBook::Sink oracle = [&](const Event& e) { expected.push_back(e); };
    for (const auto& message : admitted) {
        if (message.command.type == CommandType::Submit) reference.submit(message.command.order, oracle);
        else reference.cancel(message.command.order.id, oracle);
    }
    REQUIRE(same(actual, expected));
    REQUIRE(same(book.orders(), reference.orders()));
    REQUIRE(book.size() == 0 && book.check_invariants());
    std::cout << "PASS " << context << ": intact payloads, exact sequence, matching reference events\n";
}
}
int main(int argc, char** argv) {
    try {
        const bool stress = argc == 2 && std::string(argv[1]) == "--stress";
        if (argc > 1 && !stress) throw std::invalid_argument("Usage: concurrency_tests [--stress]");
        queue_model();
        for (const auto& config : std::vector<std::pair<std::size_t, std::size_t>>{
                 {1, 1}, {2, 3}, {4, 1}, {4, 7}, {8, 257}})
            producers(config.first, config.second, stress ? 15000 : 3000);
        std::cout << "PASS all concurrency tests (" << assertions << " assertions)\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}

