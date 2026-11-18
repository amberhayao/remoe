#pragma once
#include <chrono>

namespace remoe {
// A successful latency wait consumes a readiness signal, not a video frame.
// Retain that permission until Present actually queues a frame. Some drivers
// stop signaling after occlusion/power transitions; periodically probe with a
// nonblocking Present so a missing signal cannot permanently freeze playback.
class PresentationGate {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    explicit PresentationGate(Time now = Clock::now()) : last_attempt_(now) {}
    bool ready() const noexcept { return ready_; }
    bool acquire(bool signaled, Time now = Clock::now()) noexcept {
        if (signaled || now - last_attempt_ >= std::chrono::milliseconds(250)) ready_ = true;
        return ready_;
    }
    void completed(bool submitted, Time now = Clock::now()) noexcept {
        ready_ = !submitted;
        last_attempt_ = now;
    }
private:
    bool ready_ = false;
    Time last_attempt_;
};
} // namespace remoe
