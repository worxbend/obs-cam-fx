#pragma once

#include <csignal>
#include <pthread.h>

namespace camfx {

namespace detail {

inline sigset_t stop_signal_set() noexcept {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    return mask;
}

} // namespace detail

class ScopedStopSignalMask {
public:
    ScopedStopSignalMask() noexcept {
        const sigset_t mask = detail::stop_signal_set();
        if (::pthread_sigmask(SIG_BLOCK, &mask, &prev_mask_) == 0) {
            active_ = true;
        }
    }

    ~ScopedStopSignalMask() {
        if (active_) {
            ::pthread_sigmask(SIG_SETMASK, &prev_mask_, nullptr);
        }
    }

    ScopedStopSignalMask(const ScopedStopSignalMask&) = delete;
    ScopedStopSignalMask& operator=(const ScopedStopSignalMask&) = delete;

private:
    sigset_t prev_mask_{};
    bool active_ = false;
};

inline void block_stop_signals_in_this_thread() noexcept {
    const sigset_t mask = detail::stop_signal_set();
    (void)::pthread_sigmask(SIG_BLOCK, &mask, nullptr);
}

} // namespace camfx
