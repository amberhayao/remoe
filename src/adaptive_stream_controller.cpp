#include "adaptive_stream_controller.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace remoe {
namespace {

constexpr std::uint32_t kAbsoluteMinimumBitrate = 2'000'000;
// A complete video frame cannot be decoded until its last RTP packet arrives.
// A 2x wire rate halves the packet-drain part of a frame interval while still
// smoothing the encoder's frame-sized bursts on ordinary WAN links.
constexpr double kPacingMultiplier = 2.0;
constexpr auto kDecreaseCooldown = std::chrono::seconds(1);

std::uint32_t scaled_bitrate(std::uint32_t bitrate, double factor) {
    return static_cast<std::uint32_t>(std::llround(static_cast<double>(bitrate) * factor));
}

} // namespace

AdaptiveStreamController::AdaptiveStreamController(std::uint32_t maximum_bitrate_bps,
                                                   std::uint32_t maximum_fps, Policy policy)
    : policy_(policy), maximum_bitrate_bps_(maximum_bitrate_bps), maximum_fps_((std::max)(1u, maximum_fps)),
      minimum_bitrate_bps_((std::min)(maximum_bitrate_bps, kAbsoluteMinimumBitrate)),
      current_bitrate_bps_(maximum_bitrate_bps), capture_fps_(maximum_fps_) {}

AdaptiveStreamController::Decision AdaptiveStreamController::initial_decision() const {
    std::lock_guard lock(mutex_);
    Decision decision;
    decision.capture_fps = capture_fps_;
    decision.media_bitrate_bps = current_bitrate_bps_;
    decision.pacing_bitrate_bps = static_cast<std::uint64_t>(
        static_cast<double>(current_bitrate_bps_) * kPacingMultiplier);
    decision.pacing_interval = pacing_interval_locked();
    decision.reason = "client requested session rate";
    return decision;
}

void AdaptiveStreamController::observe_network(const NetworkFeedback& feedback,
                                                Clock::time_point now) {
    using namespace std::chrono_literals;
    std::lock_guard lock(mutex_);
    if (policy_ == Policy::Classic) return observe_classic_network_locked(feedback, now);

    // Several small RTCP NACKs can describe the same burst as one large
    // compound report. Count in a short window, not per callback.
    if (feedback.nack_packets) {
        if (!nack_packets_ || now - nack_window_start_ >= 250ms) {
            nack_window_start_ = now;
            nack_packets_ = 0;
        }
        nack_packets_ += (std::min)(8u, feedback.nack_packets);
    }
    const bool burst = nack_packets_ >= 8;
    if (burst) nack_packets_ = 0;

    bool inflated = false;
    if (feedback.round_trip_time && feedback.round_trip_time->count() > 0) {
        const auto ms = static_cast<double>(feedback.round_trip_time->count());
        if (!baseline_rtt_ms_) baseline_rtt_ms_ = ms;
        auto& baseline = *baseline_rtt_ms_;
        // Follow improvements immediately, persistent route changes slowly.
        inflated = ms > baseline + (std::max)(25.0, baseline * 0.5);
        baseline += (ms - baseline) * (ms < baseline ? 1.0 : 0.05);
        high_rtt_samples_ = inflated ? high_rtt_samples_ + 1 : 0;
    }

    if (feedback.delay_overuse && feedback.delivered_bps) {
        // Delay growth precedes loss. Use the delivery estimate only on
        // overuse: an idle desktop must not cap the next burst of motion.
        const double ratio = static_cast<double>(feedback.delivered_bps) / current_bitrate_bps_;
        reduce_locked(now, (std::clamp)(ratio * 0.85, 0.60, 0.90),
                      false, "receiver delay trend and delivered bitrate");
    } else if (feedback.loss_fraction >= 0.05) {
        reduce_locked(now, feedback.loss_fraction >= 0.20 ? 0.55 : 0.85,
                      false, "severe receiver loss");
    } else if (feedback.loss_fraction >= 0.02 || burst || (inflated && high_rtt_samples_ >= 2)) {
        reduce_locked(now, 0.90, false, "loss, NACK burst or sustained RTT growth");
    } else if (feedback.receiver_report) {
        if (feedback.loss_fraction >= 0.01 || high_rtt_samples_ || queue_delay_ms_ >= 40.0 ||
            (nack_packets_ && now - nack_window_start_ < 250ms)) {
            clean_reports_ = 0;
            return;
        }
        if (current_bitrate_bps_ == maximum_bitrate_bps_ && capture_fps_ == maximum_fps_) return;
        if (++clean_reports_ < 3 || (last_decrease_ && now - *last_decrease_ < 3s) ||
            (last_increase_ && now - *last_increase_ < 1s)) return;
        pressure_events_ = 0;
        last_increase_ = now;
        // Encoders keep the negotiated nominal FPS. Doubling the input cadence
        // can double the actual wire rate even without a CBR reset.
        if (capture_fps_ < maximum_fps_) {
            capture_fps_ = (std::min)(maximum_fps_, capture_fps_ + capture_fps_ / 4);
            publish_locked(current_bitrate_bps_, false, "stable path: restore capture rate");
        } else {
            const auto step = (std::max)(500'000u, scaled_bitrate(current_bitrate_bps_, 0.12));
            publish_locked((std::min)(maximum_bitrate_bps_, current_bitrate_bps_ + step),
                           false, "stable path: probe bandwidth");
        }
    }
}

void AdaptiveStreamController::observe_local(const LocalFeedback& feedback,
                                              Clock::time_point now) {
    std::lock_guard lock(mutex_);
    if (policy_ == Policy::Classic) return observe_classic_local_locked(feedback, now);
    const auto previous_interval = pacing_interval_locked();
    queue_delay_ms_ = (std::max)(0.0, feedback.queue_delay_ms);
    scheduler_lateness_ms_ = (std::max)(0.0, feedback.scheduler_lateness_ms);
    if (feedback.dropped_batches > previous_dropped_batches_) {
        previous_dropped_batches_ = feedback.dropped_batches;
        reduce_locked(now, 0.85, true, "bounded pacer queue dropped a video frame");
    } else if (queue_delay_ms_ >= 100.0) {
        reduce_locked(now, 0.90, false, "host pacing delay");
    } else if (pacing_interval_locked() != previous_interval) {
        publish_locked(current_bitrate_bps_, false,
                       "host scheduler selected a safer pacing interval");
    }
}

std::optional<AdaptiveStreamController::Decision>
AdaptiveStreamController::take_decision() {
    std::lock_guard lock(mutex_);
    auto decision = std::move(pending_decision_);
    pending_decision_.reset();
    return decision;
}

void AdaptiveStreamController::observe_classic_local_locked(
    const LocalFeedback& feedback, Clock::time_point now) {
    const auto previous_interval = pacing_interval_locked();
    queue_delay_ms_ = (std::max)(0.0, feedback.queue_delay_ms);
    scheduler_lateness_ms_ = (std::max)(0.0, feedback.scheduler_lateness_ms);
    if (feedback.dropped_batches > previous_dropped_batches_) {
        previous_dropped_batches_ = feedback.dropped_batches;
        clean_reports_ = 0;
        if (decrease_allowed_locked(now)) {
            last_decrease_ = now;
            publish_locked((std::max)(minimum_bitrate_bps_,
                                      scaled_bitrate(current_bitrate_bps_, 0.85)),
                           true, "bounded pacer queue dropped a video frame");
        }
    } else if (queue_delay_ms_ >= 100.0 && decrease_allowed_locked(now)) {
        clean_reports_ = 0;
        last_decrease_ = now;
        publish_locked((std::max)(minimum_bitrate_bps_,
                                  scaled_bitrate(current_bitrate_bps_, 0.90)),
                       false, "sustained host pacing delay");
    } else if (pacing_interval_locked() != previous_interval) {
        publish_locked(current_bitrate_bps_, false,
                       "host scheduler selected a safer pacing interval");
    }
}

void AdaptiveStreamController::observe_classic_network_locked(
    const NetworkFeedback& feedback, Clock::time_point now) {
    bool rtt_growth = false;
    if (feedback.round_trip_time && previous_rtt_) {
        const auto previous_ms = previous_rtt_->count();
        const auto current_ms = feedback.round_trip_time->count();
        rtt_growth = current_ms > previous_ms + 20 &&
                     current_ms * 2 > previous_ms * 3;
    }
    if (feedback.round_trip_time) previous_rtt_ = feedback.round_trip_time;

    const bool severe = feedback.loss_fraction >= 0.05;
    const bool moderate = feedback.loss_fraction >= 0.02 ||
                          feedback.nack_packets >= 8 ||
                          rtt_growth;

    if (severe) {
        clean_reports_ = 0;
        if (!decrease_allowed_locked(now)) return;
        last_decrease_ = now;
        const auto reduced = (std::max)(minimum_bitrate_bps_,
                                        scaled_bitrate(current_bitrate_bps_, 0.85));
        publish_locked(reduced, false, "severe receiver loss");
        return;
    }
    if (moderate) {
        clean_reports_ = 0;
        if (!decrease_allowed_locked(now)) return;
        last_decrease_ = now;
        publish_locked((std::max)(minimum_bitrate_bps_,
                                  scaled_bitrate(current_bitrate_bps_, 0.90)),
                       false, "loss, NACK, RTT, or pacing delay increased");
        return;
    }

    if (!feedback.receiver_report) return;

    ++clean_reports_;
    if (clean_reports_ < 3 || current_bitrate_bps_ >= maximum_bitrate_bps_ ||
        (last_decrease_ &&
         now - *last_decrease_ < std::chrono::seconds(3))) {
        return;
    }
    clean_reports_ = 0;
    const std::uint32_t additive = (std::max)(500'000u,
        scaled_bitrate(current_bitrate_bps_, 0.05));
    publish_locked((std::min)(maximum_bitrate_bps_, current_bitrate_bps_ + additive),
                   false, "three clean receiver reports");
}

bool AdaptiveStreamController::decrease_allowed_locked(
    std::chrono::steady_clock::time_point now) const {
    return !last_decrease_ ||
           now - *last_decrease_ >= kDecreaseCooldown;
}

void AdaptiveStreamController::reduce_locked(Clock::time_point now, double factor,
                                              bool force_key_frame, const char* reason) {
    clean_reports_ = 0;
    if (last_decrease_ && now - *last_decrease_ < kDecreaseCooldown) {
        if (force_key_frame) publish_locked(current_bitrate_bps_, true, reason);
        return;
    }
    if (!last_decrease_ || now - *last_decrease_ > std::chrono::seconds(3)) pressure_events_ = 0;
    last_decrease_ = now;
    const auto reduced = (std::max)(minimum_bitrate_bps_, scaled_bitrate(current_bitrate_bps_, factor));
    const auto previous_fps = capture_fps_;
    // Keep the interactive frame rate through mild dips. A fixed-FPS CBR
    // encoder already emits fewer bits per frame after a rate reduction.
    if (++pressure_events_ >= 2 &&
        (reduced <= maximum_bitrate_bps_ / 2 || reduced == minimum_bitrate_bps_)) {
        pressure_events_ = 0;
        capture_fps_ = (std::min)(capture_fps_, (std::max)(15u, capture_fps_ / 2));
    }
    if (reduced != current_bitrate_bps_ || capture_fps_ != previous_fps || force_key_frame)
        publish_locked(reduced, force_key_frame, reason);
}

std::uint32_t AdaptiveStreamController::fallback_fps(const Decision& decision,
                                                      std::uint32_t encoder_bps) const {
    if (encoder_bps <= decision.media_bitrate_bps) return decision.capture_fps;
    const auto fps = static_cast<std::uint64_t>(maximum_fps_) * decision.media_bitrate_bps / encoder_bps;
    return (std::min)(decision.capture_fps, (std::max)(5u, static_cast<std::uint32_t>(fps)));
}

void AdaptiveStreamController::publish_locked(std::uint32_t bitrate_bps,
                                               bool force_key_frame,
                                               std::string reason) {
    bitrate_bps = (std::clamp)(bitrate_bps, minimum_bitrate_bps_, maximum_bitrate_bps_);
    current_bitrate_bps_ = bitrate_bps;
    const auto interval = pacing_interval_locked();
    if (pending_decision_ && bitrate_bps == pending_decision_->media_bitrate_bps &&
        pending_decision_->capture_fps == capture_fps_ &&
        pending_decision_->pacing_interval == interval && !force_key_frame) {
        return;
    }
    Decision decision;
    decision.media_bitrate_bps = bitrate_bps;
    decision.pacing_bitrate_bps = static_cast<std::uint64_t>(
        static_cast<double>(bitrate_bps) * kPacingMultiplier);
    decision.pacing_interval = interval;
    decision.capture_fps = capture_fps_;
    decision.force_key_frame = force_key_frame || (pending_decision_ && pending_decision_->force_key_frame);
    decision.reason = std::move(reason);
    pending_decision_ = std::move(decision);
}

std::chrono::milliseconds AdaptiveStreamController::pacing_interval_locked() const {
    // At high rates a longer interval necessarily creates a larger UDP burst.
    // Never trade scheduler overhead for a 5 ms burst that cannot sustain the
    // requested throughput with a small RTP batch.
    if (scheduler_lateness_ms_ >= 4.0 && current_bitrate_bps_ <= 6'000'000u) {
        return std::chrono::milliseconds(5);
    }
    if (scheduler_lateness_ms_ >= 2.0 && current_bitrate_bps_ <= 10'000'000u) {
        return std::chrono::milliseconds(3);
    }
    return std::chrono::milliseconds(2);
}

} // namespace remoe
