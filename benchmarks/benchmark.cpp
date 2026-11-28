#include "matching/bounded_queue.hpp"
#include "matching/engine.hpp"
#include "reference_book.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace matching;
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t resting_orders = 12000;
struct Command { bool cancel; Order order; };
struct Result {
    double seconds{}, p50_ns{}, p95_ns{}, p99_ns{}, max_ns{};
    std::size_t count{}, final_orders{};
    double throughput() const { return static_cast<double>(count) / seconds; }
};
std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
Result summarize(std::vector<std::int64_t> samples, double seconds, std::size_t final_orders) {
    std::sort(samples.begin(), samples.end());
    const auto percentile = [&](double p) {
        const auto rank = static_cast<std::size_t>(std::ceil(p * static_cast<double>(samples.size())));
        return static_cast<double>(samples[rank - 1]);
    };
    return {seconds, percentile(.50), percentile(.95), percentile(.99),
            static_cast<double>(samples.back()), samples.size(), final_orders};
}
template<class Book> void seed(Book& book) {
    for (std::size_t i = 0; i < resting_orders; ++i) {
        const Side side = i % 2 == 0 ? Side::Buy : Side::Sell;
        const Price offset = static_cast<Price>(i % 50);
        book.submit({i + 1, side, OrderType::Limit,
                     side == Side::Buy ? 9900 - offset : 10100 + offset, 10});
    }
}
std::vector<Command> workload(std::size_t count) {
    std::vector<Command> commands;
    commands.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        Order order{resting_orders + i + 1, Side::Buy, OrderType::Limit, 9900, 10};
        const auto kind = i % 4;
        if (kind == 1) { order.side = Side::Sell; order.price = 10100; }
        if (kind == 2) { order.type = OrderType::Market; order.price = 0; order.quantity = 5; }
        if (kind == 3) order.id = (i / 4) % resting_orders + 1;
        commands.push_back({kind == 3, order});
    }
    return commands;
}
template<class Book> void execute(Book& book, const Command& cmd, const OrderBook::Sink& sink = {}) {
    if (cmd.cancel) book.cancel(cmd.order.id, sink);
    else book.submit(cmd.order, sink);
}
template<class Book> Result measure(Book& book, const std::vector<Command>& commands,
                                   const OrderBook::Sink& sink = {}) {
    seed(book);
    std::vector<std::int64_t> samples(commands.size());
    const auto begin = Clock::now();
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto before = now_ns();
        execute(book, commands[i], sink);
        samples[i] = now_ns() - before;
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    return summarize(std::move(samples), seconds, book.size());
}
Result concurrent() {
    struct Envelope { Order order; std::int64_t submitted_ns{}; };
    constexpr std::size_t producer_count = 4, per_producer = 4000, total = producer_count * per_producer;
    BoundedQueue<Envelope> queue(256);
    OrderBook book(resting_orders + total);
    seed(book);
    std::vector<std::thread> threads;
    std::atomic<bool> start{false};
    std::vector<std::int64_t> samples(total);
    for (std::size_t p = 0; p < producer_count; ++p) {
        threads.emplace_back([&, p] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (std::size_t i = 0; i < per_producer; ++i) {
                Envelope item{{resting_orders + p * per_producer + i + 1,
                               Side::Buy, OrderType::Limit, 9800, 10}, now_ns()};
                while (!queue.try_push(item)) std::this_thread::yield();
            }
        });
    }
    const auto begin = Clock::now();
    start.store(true, std::memory_order_release);
    for (std::size_t i = 0; i < total;) {
        Envelope item;
        if (!queue.try_pop(item)) { std::this_thread::yield(); continue; }
        book.submit(item.order);
        samples[i++] = now_ns() - item.submitted_ns;
    }
    for (auto& thread : threads) thread.join();
    const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    if (book.size() != resting_orders + total || !book.check_invariants())
        throw std::runtime_error("Concurrent benchmark lost orders or broke invariants");
    return summarize(std::move(samples), seconds, book.size());
}
void print(const char* title, const Result& r) {
    std::cout << std::left << std::setw(22) << title << std::right << std::fixed << std::setprecision(2)
              << "  " << r.throughput() << " commands/s; latency us: p50=" << r.p50_ns / 1000.0
              << " p95=" << r.p95_ns / 1000.0 << " p99=" << r.p99_ns / 1000.0
              << " max=" << r.max_ns / 1000.0 << '\n';
}
void json_result(std::ostream& out, const Result& r) {
    out << "{\"commands\":" << r.count << ",\"seconds\":" << r.seconds
        << ",\"commands_per_second\":" << r.throughput() << ",\"p50_ns\":" << r.p50_ns
        << ",\"p95_ns\":" << r.p95_ns << ",\"p99_ns\":" << r.p99_ns
        << ",\"max_ns\":" << r.max_ns << ",\"final_orders\":" << r.final_orders << '}';
}
}
int main(int argc, char** argv) {
    try {
        std::size_t count = 40000;
        std::size_t target_ms = 5;
        std::string json_path;
        bool enforce = false;
        bool enforce_ingress = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--orders" && i + 1 < argc) {
                const std::string value = argv[++i];
                if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                    throw std::invalid_argument("--orders requires a positive integer");
                count = static_cast<std::size_t>(std::stoull(value));
            } else if (arg == "--latency-target-ms" && i + 1 < argc) {
                const std::string value = argv[++i];
                if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                    throw std::invalid_argument("--latency-target-ms requires an integer in 1..1000");
                const auto parsed = std::stoull(value);
                if (parsed < 1 || parsed > 1000)
                    throw std::invalid_argument("--latency-target-ms must be 1..1000");
                target_ms = static_cast<std::size_t>(parsed);
            } else if (arg == "--json" && i + 1 < argc) json_path = argv[++i];
            else if (arg == "--enforce-latency") enforce = true;
            else if (arg == "--enforce-ingress-latency") enforce_ingress = true;
            else if (arg == "--help") {
                std::cout << "engine_bench [--orders 40000] [--json result.json] [--latency-target-ms 5]\n"
                             "             [--enforce-latency] [--enforce-ingress-latency]\n"
                             "Optional p99 gates: core + RAM event capture, and concurrent ingress, respectively.\n"
                             "Targets are ceilings, not processing delays. Run a Release build.\n";
                return 0;
            } else throw std::invalid_argument("Unknown or incomplete option: " + arg);
        }
        if (count < 8 || count > 1000000) throw std::invalid_argument("--orders must be 8..1000000");
        const double target_ns = static_cast<double>(target_ms) * 1000000.0;
        const auto commands = workload(count);
        { // Warm instruction/data paths without changing either measured book.
            OrderBook warm;
            seed(warm);
            for (std::size_t i = 0; i < std::min<std::size_t>(2000, count); ++i) execute(warm, commands[i]);
        }
        OrderBook optimized;
        matching::test::ReferenceBook reference;
        const auto fast = measure(optimized, commands);
        const auto slow = measure(reference, commands);
        OrderBook buffered_book;
        std::vector<Event> events;
        // Include initially seeded makers in the bound on possible trade events.
        events.reserve(5 * commands.size() + 2 * resting_orders);
        const OrderBook::Sink capture = [&](const Event& event) { events.push_back(event); };
        const auto buffered = measure(buffered_book, commands, capture);
        if (optimized.orders() != reference.orders() || optimized.orders() != buffered_book.orders() ||
            !optimized.check_invariants() || !buffered_book.check_invariants())
            throw std::runtime_error("Benchmark final state differs from reference");
        const auto ingress = concurrent();
        const double gain = (fast.throughput() / slow.throughput() - 1.0) * 100.0;
        std::cout << "12000 initial resting orders; mixed core stream: 50% limits, 25% markets, 25% cancels.\n"
                     "Matching runs in RAM without file I/O. Formatting/report files are written after timing.\n"
                     "Core timing excludes parsing/output; concurrency timing includes queue waiting/backpressure.\n";
        print("Optimized core", fast);
        print("Vector reference", slow);
        print("Core + RAM events", buffered);
        print("4-producer ingress", ingress);
        std::cout << "Measured throughput improvement vs vector reference: " << gain << "%\n"
                  << "Core p99 < " << target_ms << " ms: " << (fast.p99_ns < target_ns ? "PASS" : "FAIL") << '\n'
                  << "Core + RAM events p99 < " << target_ms << " ms: " << (buffered.p99_ns < target_ns ? "PASS" : "FAIL") << '\n'
                  << "Ingress p99 < " << target_ms << " ms: " << (ingress.p99_ns < target_ns ? "PASS" : "FAIL") << '\n';
        if (!json_path.empty()) {
            std::ofstream out(json_path);
            if (!out) throw std::runtime_error("Cannot open JSON output: " + json_path);
            out << std::setprecision(12) << "{\n\"schema_version\":2,\n\"storage_mode\":\"process_memory\",\n\"hardware_threads\":"
                << std::thread::hardware_concurrency() << ",\n\"initial_resting_orders\":" << resting_orders
                << ",\n\"core_latency_target_ns\":" << target_ns << ",\n\"optimized\":";
            json_result(out, fast); out << ",\n\"vector_reference\":"; json_result(out, slow);
            out << ",\n\"ram_event_capture\":"; json_result(out, buffered);
            out << ",\n\"captured_events\":" << events.size();
            out << ",\n\"concurrent_ingress\":"; json_result(out, ingress);
            out << ",\n\"throughput_improvement_percent\":" << gain
                << ",\n\"core_p99_target_passed\":" << (fast.p99_ns < target_ns ? "true" : "false")
                << ",\n\"ram_event_p99_target_passed\":" << (buffered.p99_ns < target_ns ? "true" : "false")
                << ",\n\"ingress_p99_target_passed\":" << (ingress.p99_ns < target_ns ? "true" : "false") << "\n}\n";
            out.close();
            if (!out) throw std::runtime_error("Failed to write JSON result");
        }
        return (enforce && (fast.p99_ns >= target_ns || buffered.p99_ns >= target_ns)) ||
               (enforce_ingress && ingress.p99_ns >= target_ns) ? 1 : 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

