#pragma once

// LatestSlot<T>: single-slot, latest-wins mailbox between a fast producer and
// a slower consumer (capture -> GPU processor, processor -> encoder/loopback).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <utility>

namespace camfx {

template <class T>
class LatestSlot {
public:
    LatestSlot() = default;
    LatestSlot(const LatestSlot&) = delete;
    LatestSlot& operator=(const LatestSlot&) = delete;

    void publish(T& value) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (closed_.load(std::memory_order_relaxed)) {
                return;
            }
            using std::swap;
            swap(slot_, value);
            if (fresh_) {
                dropped_.fetch_add(1, std::memory_order_relaxed);
            }
            fresh_ = true;
            published_.fetch_add(1, std::memory_order_relaxed);
        }
        cv_.notify_one();
    }

    bool wait_take(T& out, int timeout_ms) {
        std::unique_lock<std::mutex> lk(mu_);
        const auto ready = [this] {
            return fresh_ || closed_.load(std::memory_order_relaxed);
        };
        if (timeout_ms < 0) {
            cv_.wait(lk, ready);
        } else if (timeout_ms > 0) {
            cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), ready);
        }
        return take_locked(out);
    }

    bool try_take(T& out) {
        std::lock_guard<std::mutex> lk(mu_);
        return take_locked(out);
    }

    void close() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            closed_.store(true, std::memory_order_release);
            fresh_ = false;
        }
        cv_.notify_all();
    }

    void reopen() {
        std::lock_guard<std::mutex> lk(mu_);
        closed_.store(false, std::memory_order_release);
        fresh_ = false;
    }

    bool closed() const { return closed_.load(std::memory_order_acquire); }
    uint64_t published_count() const { return published_.load(std::memory_order_relaxed); }
    uint64_t dropped_count() const { return dropped_.load(std::memory_order_relaxed); }

private:
    bool take_locked(T& out) {
        if (closed_.load(std::memory_order_relaxed) || !fresh_) {
            return false;
        }
        using std::swap;
        swap(slot_, out);
        fresh_ = false;
        return true;
    }

    mutable std::mutex mu_;
    std::condition_variable cv_;
    T slot_{};
    bool fresh_ = false;
    std::atomic<bool> closed_{false};
    std::atomic<uint64_t> published_{0};
    std::atomic<uint64_t> dropped_{0};
};

} // namespace camfx
