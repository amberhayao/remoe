#pragma once

#include "host_recovery.h"

#include <cstdint>
#include <exception>
#include <new>
#include <stdexcept>

namespace remoe {

enum class HardwareEncoderBackend { OneVpl, Nvenc };

constexpr HardwareEncoderBackend alternate_encoder_backend(HardwareEncoderBackend backend) noexcept {
    return backend == HardwareEncoderBackend::OneVpl ? HardwareEncoderBackend::Nvenc : HardwareEncoderBackend::OneVpl;
}

// A failed operation may have invalidated the running hardware session.
class EncoderSessionFailure final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline void require_encoder_profile(std::uint32_t candidate, std::uint32_t negotiated) {
    if (candidate != negotiated) throw std::runtime_error("replacement encoder changed the stream profile");
}

// The attempt must stage a replacement for the already negotiated codec and
// validate its profile before committing any changes to the active stream.
template <typename Attempt, typename ReportFallback>
auto try_encoder_backends(HardwareEncoderBackend first, Attempt attempt, ReportFallback report_fallback) {
    try {
        return attempt(first);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::logic_error&) {
        throw;
    } catch (const std::exception& error) {
        report_fallback(error);
    }
    return attempt(alternate_encoder_backend(first));
}

class EncoderRecovery {
public:
    using Clock = MediaRecovery::Clock;
    static constexpr auto kMaxFailures = MediaRecovery::kMaxFailures;

    bool failed(Clock::time_point now) {
        state_ = State::Rebuild;
        return retry_.failed(now);
    }
    bool pending() const { return state_ == State::Rebuild; }
    bool ready(Clock::time_point now) const { return pending() && retry_.ready(now); }
    unsigned failures() const { return retry_.failures(); }

    void rebuilt() { state_ = State::KeyFrame; }
    bool needs_key_frame() const { return state_ == State::KeyFrame; }
    HardwareEncoderBackend next_backend(HardwareEncoderBackend active) const {
        // Try the current backend first, unless its replacement failed again
        // before completing recovery.
        return needs_key_frame() ? alternate_encoder_backend(active) : active;
    }
    bool can_send(bool key_frame, bool nonempty) const {
        return !pending() && (!needs_key_frame() || (key_frame && nonempty));
    }
    bool sent(bool key_frame, bool nonempty, bool accepted) {
        if (!accepted || !needs_key_frame() || !can_send(key_frame, nonempty)) return false;
        state_ = State::Healthy;
        retry_.succeeded();
        return true;
    }

private:
    enum class State { Healthy, Rebuild, KeyFrame };
    State state_ = State::Healthy;
    MediaRecovery retry_;
};

} // namespace remoe
