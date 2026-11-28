#include "matching/engine.hpp"

#include <algorithm>
#include <iterator>
#include <tuple>
#include <unordered_set>

namespace matching {
bool operator==(const Order& a, const Order& b) noexcept {
    return std::tie(a.id, a.side, a.type, a.price, a.quantity, a.tif) ==
           std::tie(b.id, b.side, b.type, b.price, b.quantity, b.tif);
}
bool operator==(const Event& a, const Event& b) noexcept {
    return std::tie(a.type, a.order_id, a.maker_id, a.side, a.price, a.quantity, a.reason) ==
           std::tie(b.type, b.order_id, b.maker_id, b.side, b.price, b.quantity, b.reason);
}
bool valid(const Order& o) noexcept {
    return o.id != 0 && o.quantity != 0 &&
        (o.side == Side::Buy || o.side == Side::Sell) &&
        (o.tif == TimeInForce::GTC || o.tif == TimeInForce::IOC) &&
        ((o.type == OrderType::Limit && o.price > 0) ||
         (o.type == OrderType::Market && o.price == 0));
}
const char* name(Side value) noexcept { return value == Side::Buy ? "BUY" : "SELL"; }
const char* name(EventType value) noexcept {
    switch (value) {
        case EventType::Accepted: return "ACCEPTED";
        case EventType::Trade: return "TRADE";
        case EventType::Resting: return "RESTING";
        case EventType::Cancelled: return "CANCELLED";
        case EventType::Expired: return "EXPIRED";
        case EventType::Rejected: return "REJECTED";
    }
    return "UNKNOWN";
}
const char* name(RejectReason value) noexcept {
    switch (value) {
        case RejectReason::None: return "NONE";
        case RejectReason::InvalidOrder: return "INVALID_ORDER";
        case RejectReason::DuplicateId: return "DUPLICATE_ID";
        case RejectReason::UnknownOrder: return "UNKNOWN_ORDER";
    }
    return "UNKNOWN";
}
namespace {
void emit(const OrderBook::Sink& sink, const Event& event) { if (sink) sink(event); }
}

OrderBook::OrderBook(std::size_t expected_orders) {
    index_.max_load_factor(0.7F);
    index_.reserve(expected_orders);
}

template<class Levels>
void OrderBook::match(Order& incoming, Levels& opposite, const Sink& sink) {
    while (incoming.quantity != 0 && !opposite.empty()) {
        auto level = opposite.begin();
        const Price price = level->first;
        if (incoming.type == OrderType::Limit &&
            ((incoming.side == Side::Buy && price > incoming.price) ||
             (incoming.side == Side::Sell && price < incoming.price))) break;
        auto& queue = level->second;
        while (incoming.quantity != 0 && !queue.empty()) {
            auto& maker = queue.front();
            const Quantity filled = std::min(incoming.quantity, maker.quantity);
            const OrderId maker_id = maker.id;
            incoming.quantity -= filled;
            maker.quantity -= filled;
            if (maker.quantity == 0) {
                index_.erase(maker_id);
                queue.pop_front();
            }
            emit(sink, {EventType::Trade, incoming.id, maker_id, incoming.side, price, filled});
        }
        if (queue.empty()) opposite.erase(level);
    }
}

template<class Levels>
void OrderBook::rest(Order order, Levels& levels) {
    auto& queue = levels[order.price];
    queue.push_back(order);
    index_.emplace(order.id, Location{order.side, order.price, std::prev(queue.end())});
}

bool OrderBook::submit(Order order, const Sink& sink) {
    if (!valid(order)) {
        emit(sink, {EventType::Rejected, order.id, 0, order.side, order.price,
                    order.quantity, RejectReason::InvalidOrder});
        return false;
    }
    if (index_.find(order.id) != index_.end()) {
        emit(sink, {EventType::Rejected, order.id, 0, order.side, order.price,
                    order.quantity, RejectReason::DuplicateId});
        return false;
    }
    emit(sink, {EventType::Accepted, order.id, 0, order.side, order.price, order.quantity});
    if (order.side == Side::Buy) match(order, asks_, sink);
    else match(order, bids_, sink);
    if (order.quantity != 0) {
        if (order.type == OrderType::Limit && order.tif == TimeInForce::GTC) {
            if (order.side == Side::Buy) rest(order, bids_);
            else rest(order, asks_);
            emit(sink, {EventType::Resting, order.id, 0, order.side, order.price, order.quantity});
        } else {
            emit(sink, {EventType::Expired, order.id, 0, order.side, order.price, order.quantity});
        }
    }
    return true;
}

bool OrderBook::cancel(OrderId id, const Sink& sink) {
    auto found = index_.find(id);
    if (found == index_.end()) {
        emit(sink, {EventType::Rejected, id, 0, Side::Buy, 0, 0, RejectReason::UnknownOrder});
        return false;
    }
    const Location location = found->second;
    const Order cancelled = *location.order;
    if (location.side == Side::Buy) {
        auto level = bids_.find(location.price);
        level->second.erase(location.order);
        if (level->second.empty()) bids_.erase(level);
    } else {
        auto level = asks_.find(location.price);
        level->second.erase(location.order);
        if (level->second.empty()) asks_.erase(level);
    }
    index_.erase(found);
    emit(sink, {EventType::Cancelled, id, 0, cancelled.side, cancelled.price, cancelled.quantity});
    return true;
}

std::optional<Order> OrderBook::find(OrderId id) const {
    const auto found = index_.find(id);
    if (found == index_.end()) return std::nullopt;
    return *found->second.order;
}
std::optional<Price> OrderBook::best_bid() const {
    return bids_.empty() ? std::nullopt : std::optional<Price>(bids_.begin()->first);
}
std::optional<Price> OrderBook::best_ask() const {
    return asks_.empty() ? std::nullopt : std::optional<Price>(asks_.begin()->first);
}
std::vector<Level> OrderBook::depth(std::size_t levels_per_side) const {
    std::vector<Level> result;
    auto append = [&](const auto& levels, Side side) {
        std::size_t count = 0;
        for (const auto& entry : levels) {
            if (count++ == levels_per_side) break;
            std::uint64_t quantity = 0;
            for (const auto& order : entry.second) quantity += order.quantity;
            result.push_back({side, entry.first, quantity, entry.second.size()});
        }
    };
    append(bids_, Side::Buy);
    append(asks_, Side::Sell);
    return result;
}
std::vector<Order> OrderBook::orders() const {
    std::vector<Order> result;
    result.reserve(size());
    for (const auto& level : bids_) result.insert(result.end(), level.second.begin(), level.second.end());
    for (const auto& level : asks_) result.insert(result.end(), level.second.begin(), level.second.end());
    return result;
}
bool OrderBook::check_invariants() const {
    if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) return false;
    std::unordered_set<OrderId> seen;
    auto check = [&](const auto& levels, Side side) {
        for (const auto& level : levels) {
            if (level.second.empty()) return false;
            for (auto it = level.second.begin(); it != level.second.end(); ++it) {
                const auto& order = *it;
                if (!valid(order) || order.side != side || order.price != level.first ||
                    order.type != OrderType::Limit || order.tif != TimeInForce::GTC ||
                    !seen.insert(order.id).second) return false;
                const auto indexed = index_.find(order.id);
                if (indexed == index_.end() || indexed->second.side != side ||
                    indexed->second.price != level.first || indexed->second.order != it) return false;
            }
        }
        return true;
    };
    return check(bids_, Side::Buy) && check(asks_, Side::Sell) && seen.size() == index_.size();
}
} // namespace matching
