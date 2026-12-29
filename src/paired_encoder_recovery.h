#pragma once

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace remoe::paired_encoder_recovery {

// Only operations that may damage the running encoder throw this subtype. A rejected
// bitrate Query, invalid input, and transport failures retain their original handling.
class SessionFailure final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline bool is_session_failure(const std::exception& error) noexcept {
    return dynamic_cast<const SessionFailure*>(&error) != nullptr;
}

class Recovery {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr unsigned kMaxFailures = 6;

    bool failed(Clock::time_point now) {
        ++failures_;
        pending_ = true;
        retry_at_ = now + std::chrono::milliseconds(250u << (std::min)(failures_ - 1, 3u));
        return failures_ < kMaxFailures;
    }
    bool pending() const { return pending_; }
    bool ready(Clock::time_point now) const {
        return pending_ && failures_ < kMaxFailures && now >= retry_at_;
    }
    unsigned failures() const { return failures_; }

    void rebuilt() {
        pending_ = false;
        needs_key_frame_ = true;
    }
    bool needs_key_frame() const { return needs_key_frame_; }
    bool can_send(bool key_frame) const { return !pending_ && (!needs_key_frame_ || key_frame); }

    // Called only for a real, nonempty access unit accepted by the send path.
    // Neither allocating, empty encoder output, nor a dropped key frame heals it.
    bool sent(bool key_frame) {
        if (!can_send(key_frame) || !needs_key_frame_) return false;
        needs_key_frame_ = false;
        failures_ = 0;
        return true;
    }

private:
    unsigned failures_ = 0;
    bool pending_ = false;
    bool needs_key_frame_ = false;
    Clock::time_point retry_at_{};
};

} // namespace remoe::paired_encoder_recovery
