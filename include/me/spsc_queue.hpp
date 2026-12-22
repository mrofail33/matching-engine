#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>

namespace me {

// Bounded lock-free queue for exactly one producer thread and one consumer.
//
// Each side writes only its own index. The release store on that index
// publishes the slot; the matching acquire load on the other side guarantees
// the slot's contents are visible before it is used.
template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");

public:
    // Producer only. Returns false when full.
    bool try_push(const T& value) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head - cached_tail_ == Capacity) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head - cached_tail_ == Capacity) return false;
        }
        (*slots_)[head & (Capacity - 1)] = value;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Consumer only. Returns false when empty.
    bool try_pop(T& value) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == cached_head_) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail == cached_head_) return false;
        }
        value = (*slots_)[tail & (Capacity - 1)];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

private:
    // Separate cache lines, so the two threads do not slow each other down by
    // invalidating a line they both write (false sharing).
    static constexpr std::size_t kCacheLine = 64;

    alignas(kCacheLine) std::atomic<std::size_t> head_{0};
    alignas(kCacheLine) std::size_t cached_tail_{0};  // Producer's last view of tail_.
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};
    alignas(kCacheLine) std::size_t cached_head_{0};  // Consumer's last view of head_.
    alignas(kCacheLine) std::unique_ptr<std::array<T, Capacity>> slots_ =
        std::make_unique<std::array<T, Capacity>>();
};

}  // namespace me
