#pragma once

#include <chrono>

namespace remoe {

// A latency wait grants permission, not a submitted frame. Keep the grant
// until Present actually queues a frame. Never block waiting for the first
// signal and periodically probe if it goes missing after a power/visibility change.
class PresentationGate {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    explicit PresentationGate(Time now = Clock::now()) noexcept : last_attempt_(now) {}

    [[nodiscard]] bool ready() const noexcept { return ready_; }
    bool acquire(bool signaled, Time now = Clock::now()) noexcept {
        if (signaled || now - last_attempt_ >= std::chrono::milliseconds(250)) ready_ = true;
        return ready_;
    }
    void completed(bool submitted, Time now = Clock::now()) noexcept {
        ready_ = !submitted;
        last_attempt_ = now;
    }

private:
    bool ready_ = true; // One immediate, nonblocking attempt for the first decoded candidate.
    Time last_attempt_;
};

} // namespace remoe
