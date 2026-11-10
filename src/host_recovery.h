#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

namespace remoe {
// WTS may temporarily report no console/Active session during unlock. A single
// observation must not terminate the worker that owns a healthy PeerConnection.
class SessionSwitchGuard {
public:
    using Clock = std::chrono::steady_clock;
    bool should_change(std::optional<std::uint32_t> current,
                       std::optional<std::uint32_t> observed, Clock::time_point now) {
        if (current == observed) { tracking_ = false; return false; }
        if (!current) { tracking_ = false; return observed.has_value(); }
        if (!tracking_ || candidate_ != observed) {
            tracking_ = true;
            candidate_ = observed;
            since_ = now;
        }
        const auto grace = observed ? std::chrono::seconds(2) : std::chrono::seconds(10);
        return now - since_ >= grace;
    }
private:
    bool tracking_ = false;
    std::optional<std::uint32_t> candidate_;
    Clock::time_point since_{};
};

// A media failure is recoverable in the existing transport. Retries are bounded
// and paced; the count resets only after capture AND encode succeed, not merely
// because allocating a new encoder succeeded.
class MediaRecovery {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr unsigned kMaxFailures = 6;
    bool failed(Clock::time_point now) {
        ++failures_;
        next_ = now + std::chrono::milliseconds(250u << (std::min)(failures_ - 1, 3u));
        return !exhausted();
    }
    bool ready(Clock::time_point now) const { return !exhausted() && now >= next_; }
    bool exhausted() const { return failures_ >= kMaxFailures; }
    unsigned failures() const { return failures_; }
    void succeeded() { failures_ = 0; next_ = {}; }
private:
    unsigned failures_ = 0;
    Clock::time_point next_{};
};
} // namespace remoe
