#pragma once

#include "capture_result.h"

#include <algorithm>
#include <chrono>

namespace remoe {

// DD faults are separate from device/encoder failures. Keep processing control
// traffic between capture probes instead of sleeping for the retry interval.
class DdCaptureRecovery {
public:
    using Clock = std::chrono::steady_clock;
    enum class Probe { Stop, Wait, Capture };
    enum class Action { None, RecreateDuplication, Stabilized };

    bool recovering() const noexcept { return failures_ != 0; }
    Probe probe(Clock::time_point now, bool connected) const noexcept {
        if (!connected) return Probe::Stop;
        return !recovering() || now >= next_attempt_ ? Probe::Capture : Probe::Wait;
    }

    Action observe(CaptureResult result, Clock::time_point now) noexcept {
        if (result == CaptureResult::NoFrame) return Action::None;
        if (result == CaptureResult::Frame) {
            if (!recovering()) return Action::None;
            if (good_frames_ == 0) first_good_ = now;
            if (good_frames_ < kStableFrames) ++good_frames_;
            if (good_frames_ < kStableFrames || now - first_good_ < kStabilityWindow) return Action::None;
            *this = {};
            return Action::Stabilized;
        }

        good_frames_ = 0;
        // A single usable frame between failures must not clear the backoff.
        if (failures_ < 6) ++failures_;
        next_attempt_ = now + (std::min)(std::chrono::milliseconds(100u << (failures_ - 1)),
                                         std::chrono::milliseconds(2000));
        if (result == CaptureResult::Unavailable) {
            invalid_frames_ = 0;
            return Action::None;
        }

        if (invalid_frames_ < kInvalidFramesBeforeRecreate) ++invalid_frames_;
        if (invalid_frames_ < kInvalidFramesBeforeRecreate) return Action::None;
        // A recreation is itself held until the next probe (at least 1.6 s).
        invalid_frames_ = 0;
        return Action::RecreateDuplication;
    }

private:
    static constexpr unsigned kInvalidFramesBeforeRecreate = 5;
    static constexpr unsigned kStableFrames = 3;
    static constexpr auto kStabilityWindow = std::chrono::milliseconds(1500);
    unsigned failures_ = 0;
    unsigned invalid_frames_ = 0;
    unsigned good_frames_ = 0;
    Clock::time_point first_good_{};
    Clock::time_point next_attempt_{};
};

} // namespace remoe
