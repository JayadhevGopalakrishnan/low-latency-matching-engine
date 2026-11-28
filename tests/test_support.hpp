#pragma once

#include "matching/engine.hpp"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace matching::testing {
inline std::uint64_t assertions = 0;
inline std::string context;
inline void require(bool condition, const char* expression, const char* file, int line) {
    ++assertions;
    if (!condition) throw std::runtime_error(context + "\n" + file + ":" +
        std::to_string(line) + " failed: " + expression);
}
// Compare every field independently of the production equality operators.
inline auto fields(const Order& o) {
    return std::make_tuple(o.id, o.side, o.type, o.price, o.quantity, o.tif);
}
inline auto fields(const Event& e) {
    return std::make_tuple(e.type, e.order_id, e.maker_id, e.side, e.price, e.quantity, e.reason);
}
inline bool same(const std::vector<Order>& a, const std::vector<Order>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (fields(a[i]) != fields(b[i])) return false;
    return true;
}
inline bool same(const std::vector<Event>& a, const std::vector<Event>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (fields(a[i]) != fields(b[i])) return false;
    return true;
}
inline Order limit(OrderId id, Side side, Price price, Quantity quantity = 1,
                   TimeInForce tif = TimeInForce::GTC) {
    return {id, side, OrderType::Limit, price, quantity, tif};
}
inline Order market(OrderId id, Side side, Quantity quantity) {
    return {id, side, OrderType::Market, 0, quantity, TimeInForce::IOC};
}
inline std::uint64_t volume(const std::vector<Order>& orders, Side side) {
    std::uint64_t total = 0;
    for (const auto& order : orders) if (order.side == side) total += order.quantity;
    return total;
}
}

#define REQUIRE(...) ::matching::testing::require(static_cast<bool>((__VA_ARGS__)), \
    #__VA_ARGS__, __FILE__, __LINE__)

