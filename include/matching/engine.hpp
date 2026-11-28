#pragma once

#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

namespace matching {

using OrderId = std::uint64_t;
using Price = std::int64_t; // Positive integer ticks; never floating point money.
using Quantity = std::uint32_t;
enum class Side { Buy, Sell };
enum class OrderType { Limit, Market };
enum class TimeInForce { GTC, IOC };
enum class EventType { Accepted, Trade, Resting, Cancelled, Expired, Rejected };
enum class RejectReason { None, InvalidOrder, DuplicateId, UnknownOrder };

struct Order {
    OrderId id{};
    Side side{Side::Buy};
    OrderType type{OrderType::Limit};
    Price price{};
    Quantity quantity{};
    TimeInForce tif{TimeInForce::GTC};
};

struct Event {
    EventType type{};
    OrderId order_id{}; // Incoming order, or cancelled/rejected order.
    OrderId maker_id{}; // Nonzero only for a trade.
    Side side{};       // Incoming/cancelled order side.
    Price price{};     // Trade executes at the resting maker price.
    Quantity quantity{};
    RejectReason reason{RejectReason::None};
};

bool operator==(const Order& a, const Order& b) noexcept;
bool operator==(const Event& a, const Event& b) noexcept;
bool valid(const Order& order) noexcept;
const char* name(Side value) noexcept;
const char* name(EventType value) noexcept;
const char* name(RejectReason value) noexcept;

struct Level {
    Side side;
    Price price;
    std::uint64_t quantity;
    std::size_t orders;
};

// The live order book and ID index reside in process memory; no disk I/O is
// performed by the core. One writer owns each book. A sink must not throw or re-enter it.
// An empty sink avoids event allocation and output overhead in benchmarks.
class OrderBook {
public:
    using Sink = std::function<void(const Event&)>;
    explicit OrderBook(std::size_t expected_orders = 16384);
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&) = delete;
    OrderBook& operator=(OrderBook&&) = delete;

    bool submit(Order order, const Sink& sink = {});
    bool cancel(OrderId id, const Sink& sink = {});
    std::optional<Order> find(OrderId id) const;
    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    std::size_t size() const noexcept { return index_.size(); }
    std::vector<Level> depth(std::size_t levels_per_side = 10) const;
    std::vector<Order> orders() const; // Bid/ask best-price order, then FIFO.
    bool check_invariants() const;     // Full scan for testing/debugging only.

private:
    using Queue = std::list<Order>;
    using Bids = std::map<Price, Queue, std::greater<Price>>;
    using Asks = std::map<Price, Queue>;
    struct Location { Side side; Price price; Queue::iterator order; };
    Bids bids_;
    Asks asks_;
    std::unordered_map<OrderId, Location> index_;

    template<class Levels>
    void match(Order& incoming, Levels& opposite, const Sink& sink);
    template<class Levels>
    void rest(Order order, Levels& levels);
};

} // namespace matching

