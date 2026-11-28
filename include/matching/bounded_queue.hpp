#pragma once

#include <cstddef>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace matching {

// Bounded multi-producer/single-consumer ingress. The mutex defines admission
// order across producers; FIFO is preserved once admitted. No per-push allocation.
// try_push(false) means backpressure: callers must retry or reject explicitly.
// A short mutex critical section is intentional; this is not a lock-free queue.
template<class T>
class BoundedQueue {
    static_assert(std::is_nothrow_copy_assignable<T>::value,
                  "Queue messages must have non-throwing copy assignment");
public:
    explicit BoundedQueue(std::size_t capacity) : slots_(capacity) {
        if (capacity == 0) throw std::invalid_argument("Queue capacity must be positive");
    }
    bool try_push(const T& item) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (count_ == slots_.size()) return false;
        slots_[tail_] = item;
        tail_ = (tail_ + 1) % slots_.size();
        ++count_;
        return true;
    }
    bool try_pop(T& item) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (count_ == 0) return false;
        item = slots_[head_];
        head_ = (head_ + 1) % slots_.size();
        --count_;
        return true;
    }
private:
    std::vector<T> slots_;
    std::mutex mutex_;
    std::size_t head_{}, tail_{}, count_{};
};

} // namespace matching

