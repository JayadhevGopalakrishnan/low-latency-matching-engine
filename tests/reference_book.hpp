#pragma once

// Deliberately slow independent oracle: unsorted vector, linear duplicate lookup,
// full scan for every next maker. Insertion position breaks same-price ties.
// Shared only: public value types, event names and equality operators.
#include "matching/engine.hpp"
#include <algorithm>
#include <vector>

namespace matching::test {
class ReferenceBook {
public:
    bool submit(Order order, const OrderBook::Sink& sink = {}) {
        const bool legal = order.id > 0 && order.quantity > 0 &&
            (order.side == Side::Buy || order.side == Side::Sell) &&
            (order.tif == TimeInForce::GTC || order.tif == TimeInForce::IOC) &&
            ((order.type == OrderType::Market && order.price == 0) ||
             (order.type == OrderType::Limit && order.price > 0));
        if (!legal) {
            send(sink, {EventType::Rejected, order.id, 0, order.side, order.price,
                        order.quantity, RejectReason::InvalidOrder});
            return false;
        }
        for (const auto& active : orders_) {
            if (active.id == order.id) {
                send(sink, {EventType::Rejected, order.id, 0, order.side, order.price,
                            order.quantity, RejectReason::DuplicateId});
                return false;
            }
        }
        send(sink, {EventType::Accepted, order.id, 0, order.side, order.price, order.quantity});
        while (order.quantity > 0) {
            std::size_t best = orders_.size();
            for (std::size_t i = 0; i < orders_.size(); ++i) {
                const auto& candidate = orders_[i];
                if (candidate.side == order.side) continue;
                if (order.type == OrderType::Limit &&
                    ((order.side == Side::Buy && candidate.price > order.price) ||
                     (order.side == Side::Sell && candidate.price < order.price))) continue;
                if (best == orders_.size() ||
                    (order.side == Side::Buy && candidate.price < orders_[best].price) ||
                    (order.side == Side::Sell && candidate.price > orders_[best].price)) best = i;
            }
            if (best == orders_.size()) break;
            auto& maker = orders_[best];
            const Quantity filled = std::min(order.quantity, maker.quantity);
            send(sink, {EventType::Trade, order.id, maker.id, order.side, maker.price, filled});
            order.quantity -= filled;
            maker.quantity -= filled;
            if (maker.quantity == 0) orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(best));
        }
        if (order.quantity != 0) {
            if (order.type == OrderType::Limit && order.tif == TimeInForce::GTC) {
                orders_.push_back(order);
                send(sink, {EventType::Resting, order.id, 0, order.side, order.price, order.quantity});
            } else send(sink, {EventType::Expired, order.id, 0, order.side, order.price, order.quantity});
        }
        return true;
    }
    bool cancel(OrderId id, const OrderBook::Sink& sink = {}) {
        for (auto it = orders_.begin(); it != orders_.end(); ++it) {
            if (it->id != id) continue;
            send(sink, {EventType::Cancelled, id, 0, it->side, it->price, it->quantity});
            orders_.erase(it);
            return true;
        }
        send(sink, {EventType::Rejected, id, 0, Side::Buy, 0, 0, RejectReason::UnknownOrder});
        return false;
    }
    std::vector<Order> orders() const {
        auto sorted = orders_;
        std::stable_sort(sorted.begin(), sorted.end(), [](const Order& a, const Order& b) {
            if (a.side != b.side) return a.side == Side::Buy;
            return a.side == Side::Buy ? a.price > b.price : a.price < b.price;
        });
        return sorted;
    }
    std::size_t size() const { return orders_.size(); }
private:
    std::vector<Order> orders_;
    static void send(const OrderBook::Sink& sink, const Event& event) { if (sink) sink(event); }
};
} // namespace matching::test

