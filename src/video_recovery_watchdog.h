#pragma once
#include <chrono>
#include <optional>
namespace remoe {
// Called under the session mutex. Packet hints may be one-shot, but recovery
// must also run from a timer when no further packet or user input arrives.
class VideoRecoveryWatchdog {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    explicit VideoRecoveryWatchdog(Time now = Clock::now()) : started_(now), packet_(now), queued_(now) {}
    void packet_received(Time now = Clock::now()) noexcept { packet_ = now; }
    void frame_queued(Time now = Clock::now()) noexcept { queued_ = now; had_frame_ = true; }
    bool needs_recovery(bool waiting_for_key_frame, Time now = Clock::now()) const noexcept {
        if (!had_frame_ && now - started_ < std::chrono::seconds(1)) return false;
        return waiting_for_key_frame || now - queued_ >= std::chrono::seconds(3);
    }
    bool reserve_request(Time now = Clock::now()) noexcept {
        if (requested_ && now - *requested_ < std::chrono::seconds(1)) return false;
        requested_ = now;
        return true;
    }
    auto packet_silence_ms(Time now = Clock::now()) const noexcept {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now-packet_).count();
    }
    auto frame_silence_ms(Time now = Clock::now()) const noexcept {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now-queued_).count();
    }
private:
    Time started_, packet_, queued_;
    std::optional<Time> requested_;
    bool had_frame_ = false;
};
} // namespace remoe
