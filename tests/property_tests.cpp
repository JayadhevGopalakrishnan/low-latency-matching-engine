#include "matching/replay.hpp"
#include "reference_book.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <string>

using namespace matching;
using namespace matching::testing;
namespace {
class Audit {
public:
    OrderBook book{8}; // Force hash growth/rehashing in longer traces.
    test::ReferenceBook reference;

    void apply(const Command& command) {
        const auto before = book.orders();
        std::vector<Event> actual, expected;
        const OrderBook::Sink sink = [&](const Event& e) { actual.push_back(e); };
        const OrderBook::Sink oracle = [&](const Event& e) { expected.push_back(e); };
        if (command.type == CommandType::Snapshot) { check_depth(); return; }
        const bool submit = command.type == CommandType::Submit;
        const bool accepted = submit ? book.submit(command.order, sink) : book.cancel(command.order.id, sink);
        const bool oracle_accepted = submit ? reference.submit(command.order, oracle) :
                                             reference.cancel(command.order.id, oracle);
        const auto after = book.orders();
        REQUIRE(accepted == oracle_accepted);
        REQUIRE(same(actual, expected));
        REQUIRE(same(after, reference.orders()));
        REQUIRE(book.check_invariants());
        REQUIRE(book.size() == after.size());
        REQUIRE(!actual.empty());
        if (!accepted) {
            REQUIRE(actual.size() == 1 && actual[0].type == EventType::Rejected);
            REQUIRE(same(before, after));
            return;
        }
        if (!submit) {
            REQUIRE(actual.size() == 1 && actual[0].type == EventType::Cancelled);
            const auto found = std::find_if(before.begin(), before.end(), [&](const Order& o) {
                return o.id == command.order.id;
            });
            REQUIRE(found != before.end());
            REQUIRE(actual[0].quantity == found->quantity && actual[0].side == found->side);
            REQUIRE(volume(before, found->side) == volume(after, found->side) + found->quantity);
            const Side opposite = found->side == Side::Buy ? Side::Sell : Side::Buy;
            REQUIRE(volume(before, opposite) == volume(after, opposite));
            REQUIRE(!book.find(found->id));
            return;
        }
        const auto& incoming = command.order;
        REQUIRE(actual.front().type == EventType::Accepted);
        REQUIRE(actual.front().quantity == incoming.quantity);
        REQUIRE(actual.front().order_id == incoming.id);
        auto ledger = before;
        std::uint64_t filled = 0, expired = 0, rested = 0;
        Quantity remaining = incoming.quantity;
        bool terminal = false;
        for (std::size_t i = 1; i < actual.size(); ++i) {
            const auto& event = actual[i];
            REQUIRE(event.order_id == incoming.id && event.side == incoming.side);
            REQUIRE(event.reason == RejectReason::None);
            if (event.type == EventType::Trade) {
                REQUIRE(!terminal && event.quantity > 0 && event.quantity <= remaining);
                // The snapshot is in price-time order. The first still-live,
                // eligible maker must execute, with no skipped better maker.
                auto maker = std::find_if(ledger.begin(), ledger.end(), [&](const Order& o) {
                    return o.quantity > 0 && o.side != incoming.side &&
                        (incoming.type == OrderType::Market ||
                         (incoming.side == Side::Buy ? o.price <= incoming.price : o.price >= incoming.price));
                });
                REQUIRE(maker != ledger.end());
                REQUIRE(event.maker_id == maker->id && event.price == maker->price);
                REQUIRE(event.quantity == std::min(remaining, maker->quantity));
                remaining -= event.quantity;
                maker->quantity -= event.quantity;
                filled += event.quantity;
            } else {
                REQUIRE(!terminal && i + 1 == actual.size());
                REQUIRE(event.quantity > 0 && event.quantity == remaining);
                REQUIRE(event.type == EventType::Resting || event.type == EventType::Expired);
                terminal = true;
                if (event.type == EventType::Resting) {
                    REQUIRE(incoming.type == OrderType::Limit && incoming.tif == TimeInForce::GTC);
                    REQUIRE(event.price == incoming.price);
                    rested = event.quantity;
                } else {
                    REQUIRE(incoming.type == OrderType::Market || incoming.tif == TimeInForce::IOC);
                    expired = event.quantity;
                }
            }
        }
        REQUIRE(filled + rested + expired == incoming.quantity);
        const auto own = book.find(incoming.id);
        REQUIRE(own.has_value() == (rested != 0));
        if (own) REQUIRE(own->quantity == rested && own->price == incoming.price);
        const Side opposite = incoming.side == Side::Buy ? Side::Sell : Side::Buy;
        REQUIRE(volume(before, incoming.side) + incoming.quantity ==
                volume(after, incoming.side) + filled + expired);
        REQUIRE(volume(before, opposite) == volume(after, opposite) + filled);
        for (const auto& maker : ledger) {
            const auto live = book.find(maker.id);
            REQUIRE(live.has_value() == (maker.quantity != 0));
            if (live) REQUIRE(fields(*live) == fields(maker));
        }
    }

    void check_depth() {
        const auto orders = reference.orders();
        std::vector<Level> full;
        for (const auto& order : orders) {
            if (full.empty() || full.back().side != order.side || full.back().price != order.price)
                full.push_back({order.side, order.price, 0, 0});
            full.back().quantity += order.quantity;
            ++full.back().orders;
            const auto found = book.find(order.id);
            REQUIRE(found && fields(*found) == fields(order));
        }
        for (std::size_t limit : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{1000}}) {
            std::vector<Level> expected;
            std::size_t bids = 0, asks = 0;
            for (const auto& level : full) {
                auto& count = level.side == Side::Buy ? bids : asks;
                if (count++ < limit) expected.push_back(level);
            }
            const auto actual = book.depth(limit);
            REQUIRE(actual.size() == expected.size());
            for (std::size_t i = 0; i < actual.size(); ++i)
                REQUIRE(std::tie(actual[i].side, actual[i].price, actual[i].quantity, actual[i].orders) ==
                        std::tie(expected[i].side, expected[i].price, expected[i].quantity, expected[i].orders));
        }
        std::optional<Price> bid, ask;
        for (const auto& level : full) {
            if (level.side == Side::Buy && !bid) bid = level.price;
            if (level.side == Side::Sell && !ask) ask = level.price;
        }
        REQUIRE(book.best_bid() == bid && book.best_ask() == ask);
    }
};

Command generated(std::mt19937& rng, std::size_t step) {
    const OrderId id = rng() % 256;
    if (rng() % 5 == 0) return {CommandType::Cancel, limit(id, Side::Buy, 1)};
    Order order = limit(id, rng() % 2 == 0 ? Side::Buy : Side::Sell,
        90 + static_cast<Price>(rng() % 21), static_cast<Quantity>(rng() % 50),
        rng() % 3 == 0 ? TimeInForce::IOC : TimeInForce::GTC);
    if (rng() % 4 == 0) { order.type = OrderType::Market; order.price = 0; }
    if (step % 101 == 0) order.quantity = std::numeric_limits<Quantity>::max();
    if (step % 149 == 0) order.price = std::numeric_limits<Price>::max();
    if (step % 211 == 0) order.id = std::numeric_limits<OrderId>::max();
    if (step % 79 == 0) order.price = -1;
    if (step % 103 == 0) order.side = static_cast<Side>(9);
    if (step % 137 == 0) order.type = static_cast<OrderType>(9);
    if (step % 173 == 0) order.tif = static_cast<TimeInForce>(9);
    return {CommandType::Submit, order};
}
void generated_traces(bool stress) {
    const std::uint32_t seeds = stress ? 32 : 10;
    const std::size_t steps = stress ? 50000 : 10000;
    for (std::uint32_t seed = 1; seed <= seeds; ++seed) {
        Audit audit;
        std::mt19937 rng(seed * 7919);
        for (std::size_t step = 0; step < steps; ++step) {
            context = "generated seed=" + std::to_string(seed * 7919) + " step=" + std::to_string(step);
            audit.apply(generated(rng, step));
            if (step % 97 == 0) audit.check_depth();
        }
        audit.check_depth();
    }
    std::cout << "PASS " << seeds * steps << " generated commands: oracle + independent volume/event accounting\n";
}
void exhaustive_short_traces() {
    using C = CommandType;
    const std::vector<Command> alphabet{
        {C::Submit, limit(1, Side::Buy, 100)}, {C::Submit, limit(2, Side::Buy, 99, 2)},
        {C::Submit, limit(3, Side::Sell, 100)}, {C::Submit, limit(2, Side::Sell, 101, 2)},
        {C::Submit, market(4, Side::Buy, 2)}, {C::Submit, market(4, Side::Sell, 3)},
        {C::Submit, limit(5, Side::Buy, 100, 2, TimeInForce::IOC)},
        {C::Submit, limit(5, Side::Sell, 100, 2, TimeInForce::IOC)},
        {C::Cancel, limit(1, Side::Buy, 1)}, {C::Cancel, limit(2, Side::Buy, 1)},
        {C::Submit, limit(1, Side::Buy, 100, 0)}, {C::Submit, limit(6, Side::Sell, 0)}
    };
    const std::size_t cases = alphabet.size() * alphabet.size() * alphabet.size() * alphabet.size();
    for (std::size_t n = 0; n < cases; ++n) {
        Audit audit;
        std::size_t code = n;
        context = "exhaustive trace=" + std::to_string(n) + " (four base-12 action indices, least significant first)";
        for (std::size_t step = 0; step < 4; ++step) {
            audit.apply(alphabet[code % alphabet.size()]); code /= alphabet.size();
        }
        audit.check_depth();
    }
    std::cout << "PASS " << cases << " exhaustive length-4 traces over 12 trading/cancel/invalid actions\n";
}
enum class Transform { Shift, Mirror, Scale };
Order transform(Order order, Transform how) {
    if (how == Transform::Mirror) order.side = order.side == Side::Buy ? Side::Sell : Side::Buy;
    if (order.type == OrderType::Limit) {
        if (how == Transform::Shift) order.price += 1234;
        if (how == Transform::Mirror) order.price = 200 - order.price;
    }
    if (how == Transform::Scale) order.quantity *= 7;
    return order;
}
Event transform(Event event, Transform how) {
    if (how == Transform::Mirror && event.reason != RejectReason::UnknownOrder)
        event.side = event.side == Side::Buy ? Side::Sell : Side::Buy;
    if (event.price > 0) {
        if (how == Transform::Shift) event.price += 1234;
        if (how == Transform::Mirror) event.price = 200 - event.price;
    }
    if (how == Transform::Scale) event.quantity *= 7;
    return event;
}
void metamorphic_traces() {
    for (const auto how : {Transform::Shift, Transform::Mirror, Transform::Scale}) {
        OrderBook original(8), changed(8);
        std::mt19937 rng(20261128);
        for (std::size_t step = 0; step < 10000; ++step) {
            context = "metamorphic transform=" + std::to_string(static_cast<int>(how)) + " step=" + std::to_string(step);
            const OrderId id = rng() % 96;
            std::vector<Event> a, b;
            const OrderBook::Sink sink_a = [&](const Event& event) { a.push_back(event); };
            const OrderBook::Sink sink_b = [&](const Event& event) { b.push_back(event); };
            if (rng() % 5 == 0) REQUIRE(original.cancel(id, sink_a) == changed.cancel(id, sink_b));
            else {
                Order order = limit(id, rng() % 2 == 0 ? Side::Buy : Side::Sell,
                    90 + static_cast<Price>(rng() % 21), static_cast<Quantity>(rng() % 30),
                    rng() % 3 == 0 ? TimeInForce::IOC : TimeInForce::GTC);
                if (rng() % 4 == 0) { order.type = OrderType::Market; order.price = 0; }
                REQUIRE(original.submit(order, sink_a) == changed.submit(transform(order, how), sink_b));
            }
            REQUIRE(a.size() == b.size());
            for (std::size_t i = 0; i < a.size(); ++i) REQUIRE(fields(transform(a[i], how)) == fields(b[i]));
            auto expected = original.orders();
            for (auto& order : expected) order = transform(order, how);
            auto actual = changed.orders();
            const auto by_id = [](const Order& x, const Order& y) { return x.id < y.id; };
            std::sort(expected.begin(), expected.end(), by_id);
            std::sort(actual.begin(), actual.end(), by_id);
            REQUIRE(same(actual, expected));
            REQUIRE(original.check_invariants() && changed.check_invariants());
        }
    }
    std::cout << "PASS 30000 paired metamorphic steps: price shifts, side/price reflection, quantity scaling\n";
}
void replay_matches_incremental() {
    context = "RAM replay versus independent incremental reference";
    std::mt19937 rng(424242);
    std::vector<Command> commands;
    test::ReferenceBook reference;
    std::vector<OutputRow> expected;
    const OrderBook::Sink sink = [&](const Event& e) {
        expected.push_back({name(e.type), e.order_id, e.maker_id, e.side, e.price, e.quantity, e.reason});
    };
    for (std::size_t i = 0; i < 20000; ++i) {
        auto command = i % 31 == 0 ? Command{CommandType::Snapshot, {}} : generated(rng, i);
        commands.push_back(command);
        if (command.type == CommandType::Submit) reference.submit(command.order, sink);
        else if (command.type == CommandType::Cancel) reference.cancel(command.order.id, sink);
        else {
            std::vector<Level> levels;
            for (const auto& order : reference.orders()) {
                if (levels.empty() || levels.back().side != order.side || levels.back().price != order.price)
                    levels.push_back({order.side, order.price, 0, 0});
                levels.back().quantity += order.quantity; ++levels.back().orders;
            }
            std::size_t bids = 0, asks = 0;
            for (const auto& level : levels) {
                auto& count = level.side == Side::Buy ? bids : asks;
                if (count++ < 10) expected.push_back({"LEVEL", 0, static_cast<OrderId>(level.orders), level.side,
                                                    level.price, level.quantity, RejectReason::None});
            }
        }
    }
    const auto result = replay(commands);
    REQUIRE(result.rows.size() == expected.size());
    REQUIRE(same(result.final_orders, reference.orders()));
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = result.rows[i]; const auto& b = expected[i];
        REQUIRE(std::string(a.type) == b.type);
        REQUIRE(std::tie(a.order_id, a.maker_id, a.side, a.price, a.quantity, a.reason) ==
                std::tie(b.order_id, b.maker_id, b.side, b.price, b.quantity, b.reason));
    }
    REQUIRE(same(replay(commands).final_orders, result.final_orders));
    bool invalid = false;
    try { replay({{static_cast<CommandType>(9), {}}}); }
    catch (const std::invalid_argument&) { invalid = true; }
    REQUIRE(invalid);
    std::cout << "PASS 20000-command RAM replay: all captured events/depth rows match independent reference\n";
}
}
int main(int argc, char** argv) {
    try {
        const bool stress = argc == 2 && std::string(argv[1]) == "--stress";
        if (argc > 1 && !stress) throw std::invalid_argument("Usage: property_tests [--stress]");
        exhaustive_short_traces();
        generated_traces(stress);
        metamorphic_traces();
        replay_matches_incremental();
        std::cout << "PASS all property tests (" << assertions << " assertions)\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
