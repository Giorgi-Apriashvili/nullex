#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace nullex::core {

inline constexpr std::size_t cache_line_bytes = 64;

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // intentional cache-line padding to prevent false sharing
#endif

// Lock-free, bounded, wait-free single-producer single-consumer ring buffer.
// Capacity is rounded up to a power of two for bitmask indexing.
template <typename T>
class SpscRingBuffer {
public:
    explicit SpscRingBuffer(std::size_t min_capacity)
        : capacity_(std::bit_ceil(min_capacity < 2 ? std::size_t{2} : min_capacity)),
          mask_(capacity_ - 1),
          slots_(capacity_) {}

    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;

    [[nodiscard]] bool try_push(T item) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & mask_;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        slots_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::optional<T> try_pop() {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return std::nullopt;
        T item = std::move(slots_[tail]);
        tail_.store((tail + 1) & mask_, std::memory_order_release);
        return item;
    }

    [[nodiscard]] std::size_t approx_size() const {
        const std::size_t h = head_.load(std::memory_order_acquire);
        const std::size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & mask_;
    }

    [[nodiscard]] std::size_t capacity() const { return capacity_ - 1; }
    [[nodiscard]] bool empty() const { return approx_size() == 0; }

private:
    std::size_t capacity_;
    std::size_t mask_;
    std::vector<T> slots_;
    alignas(cache_line_bytes) std::atomic<std::size_t> head_{0};
    alignas(cache_line_bytes) std::atomic<std::size_t> tail_{0};
};

#ifdef _MSC_VER
#pragma warning(pop)
#endif

// High-throughput multi-producer single-consumer batched queue for streaming
// events from parallel I/O and worker threads to a single consumer (e.g. UI or log writer).
template <typename T>
class MpscBatchQueue {
public:
    void push(T item) {
        std::scoped_lock lock(mutex_);
        queue_.push_back(std::move(item));
    }

    void push_batch(std::vector<T> items) {
        if (items.empty()) return;
        std::scoped_lock lock(mutex_);
        for (auto& item : items) queue_.push_back(std::move(item));
    }

    [[nodiscard]] std::vector<T> drain(std::size_t max_items = 0) {
        std::scoped_lock lock(mutex_);
        if (queue_.empty()) return {};
        if (max_items == 0 || max_items >= queue_.size()) {
            std::vector<T> out;
            out.reserve(queue_.size());
            for (auto& item : queue_) out.push_back(std::move(item));
            queue_.clear();
            return out;
        }
        std::vector<T> out;
        out.reserve(max_items);
        for (std::size_t i = 0; i < max_items; ++i) {
            out.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
        return out;
    }

    [[nodiscard]] std::size_t size() const {
        std::scoped_lock lock(mutex_);
        return queue_.size();
    }

    [[nodiscard]] bool empty() const {
        std::scoped_lock lock(mutex_);
        return queue_.empty();
    }

private:
    mutable std::mutex mutex_;
    std::deque<T> queue_;
};

} // namespace nullex::core
