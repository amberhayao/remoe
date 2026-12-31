#pragma once

#include <chrono>
#include <optional>

namespace remoe {

// Session-local; serialize all events with the session mutex.
class VideoRecoveryWatchdog {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    enum class Reason { None, WaitingForKey, NoCompleteFrame, NoDecodedFrame, QuietProbe };

    explicit VideoRecoveryWatchdog(Time now = Clock::now()) noexcept
        : started_(now), last_packet_(now), last_queued_(now) {}

    void packet_received(Time now = Clock::now(), bool current_frame = true) noexcept {
        last_packet_ = now;
        if (current_frame && !assembly_pending_) assembly_pending_ = now;
    }

    void frame_queued(Time now = Clock::now()) noexcept {
        last_queued_ = now;
        assembly_pending_.reset();
        if (!decode_pending_) decode_pending_ = now;
        had_queued_frame_ = true;
        quiet_probed_ = false;
    }

    void frame_decoded() noexcept { decode_pending_.reset(); }

    [[nodiscard]] Reason timer_reason(bool waiting_for_key, Time now = Clock::now()) const noexcept {
        if (!had_queued_frame_ && now - started_ < kStartGrace) return Reason::None;
        if (waiting_for_key) return Reason::WaitingForKey;
        if ((!had_queued_frame_ && now - started_ >= kStall) ||
            (assembly_pending_ && now - *assembly_pending_ >= kStall)) {
            return Reason::NoCompleteFrame;
        }
        if (decode_pending_ && now - *decode_pending_ >= kStall) return Reason::NoDecodedFrame;
        // A healthy Desktop Duplication host can be silent on a static screen.
        // Probe once per quiet spell rather than requesting a key every second.
        if (had_queued_frame_ && !assembly_pending_ && !decode_pending_ && !quiet_probed_ &&
            now - last_queued_ >= kStall) return Reason::QuietProbe;
        return Reason::None;
    }

    bool reserve_request(Reason reason, Time now = Clock::now()) noexcept {
        if (reason == Reason::None || (last_request_ && now - *last_request_ < kRetry)) return false;
        last_request_ = now;
        if (reason == Reason::NoDecodedFrame) decode_pending_ = now;
        if (reason == Reason::QuietProbe) quiet_probed_ = true;
        return true;
    }

    [[nodiscard]] auto packet_silence_ms(Time now = Clock::now()) const noexcept {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now - last_packet_).count();
    }
    [[nodiscard]] auto frame_silence_ms(Time now = Clock::now()) const noexcept {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now - last_queued_).count();
    }

private:
    static constexpr auto kStartGrace = std::chrono::seconds(1);
    static constexpr auto kStall = std::chrono::seconds(3);
    static constexpr auto kRetry = std::chrono::seconds(1);
    Time started_, last_packet_, last_queued_;
    std::optional<Time> assembly_pending_, decode_pending_, last_request_;
    bool had_queued_frame_ = false;
    bool quiet_probed_ = false;
};

} // namespace remoe
