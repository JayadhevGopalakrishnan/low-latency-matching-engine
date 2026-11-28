#pragma once

#include "matching/engine.hpp"
#include <stdexcept>

namespace matching {

enum class CommandType { Submit, Cancel, Snapshot };
struct Command {
    CommandType type{CommandType::Submit};
    Order order{}; // Cancellation uses order.id; snapshots ignore order.
};

// Values only: formatting and file/console output happen after the replay.
struct OutputRow {
    const char* type;
    OrderId order_id;
    OrderId maker_id; // For LEVEL rows this is the number of orders at the level.
    Side side;
    Price price;
    std::uint64_t quantity;
    RejectReason reason;
};
struct ReplayResult {
    std::vector<OutputRow> rows;
    std::vector<Order> final_orders;
};

// All input is already in RAM. This function performs no explicit file/console
// I/O. The caller is responsible for the initial load and eventual output.
inline ReplayResult replay(const std::vector<Command>& commands) {
    ReplayResult result;
    std::size_t capacity = 0, submissions = 0;
    for (const auto& command : commands) {
        if (command.type != CommandType::Submit && command.type != CommandType::Cancel &&
            command.type != CommandType::Snapshot) throw std::invalid_argument("Invalid replay command");
        // Each fill exhausts a maker or incoming order. Across an initially
        // empty replay, trade events are bounded by twice the submit count.
        // Five rows per submit covers accepted/rejected, trades, and residuals.
        const std::size_t extra = command.type == CommandType::Snapshot ? 20 :
                                  command.type == CommandType::Submit ? 5 : 1;
        if (capacity > result.rows.max_size() - extra) throw std::length_error("Replay too large");
        capacity += extra;
        if (command.type == CommandType::Submit) ++submissions;
    }
    result.rows.reserve(capacity); // Event capture does not grow the vector during matching.
    OrderBook book(submissions);
    const OrderBook::Sink capture = [&](const Event& e) {
        result.rows.push_back({name(e.type), e.order_id, e.maker_id, e.side, e.price, e.quantity, e.reason});
    };
    for (const auto& command : commands) {
        if (command.type == CommandType::Submit) book.submit(command.order, capture);
        else if (command.type == CommandType::Cancel) book.cancel(command.order.id, capture);
        else {
            for (const auto& level : book.depth(10))
                result.rows.push_back({"LEVEL", 0, static_cast<OrderId>(level.orders), level.side,
                                       level.price, level.quantity, RejectReason::None});
        }
    }
    result.final_orders = book.orders();
    return result;
}

} // namespace matching
