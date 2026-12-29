#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace remoe {

// Only for paced CBR video. Capture throttling happens before encoding so
// skipping a desktop update never breaks the decoder's reference chain.
class AdaptiveStreamController {
public:
    using Clock = std::chrono::steady_clock;
    enum class Policy { Classic, WeakNetwork };
    struct Decision {
        std::uint32_t media_bitrate_bps = 0;
        std::uint32_t capture_fps = 0;
        std::uint64_t pacing_bitrate_bps = 0;
        std::chrono::milliseconds pacing_interval{2};
        bool force_key_frame = false;
        std::string reason;
    };

    struct NetworkFeedback {
        bool receiver_report = false;
        std::uint32_t delivered_bps = 0;
        bool delay_overuse = false;
        double loss_fraction = 0.0;
        std::uint32_t nack_packets = 0;
        std::optional<std::chrono::milliseconds> round_trip_time;
    };

    struct LocalFeedback {
        double queue_delay_ms = 0.0;
        double scheduler_lateness_ms = 0.0;
        std::uint64_t dropped_batches = 0;
    };

    explicit AdaptiveStreamController(std::uint32_t maximum_bitrate_bps, std::uint32_t maximum_fps = 60,
                                      Policy policy = Policy::Classic);

    [[nodiscard]] Decision initial_decision() const;
    void observe_network(const NetworkFeedback& feedback, Clock::time_point now = Clock::now());
    void observe_local(const LocalFeedback& feedback, Clock::time_point now = Clock::now());
    [[nodiscard]] std::optional<Decision> take_decision();
    // Estimate an input cadence when a driver cannot change its nominal CBR.
    [[nodiscard]] std::uint32_t fallback_fps(const Decision& decision,
                                             std::uint32_t encoder_bps) const;

private:
    void observe_classic_network_locked(const NetworkFeedback& feedback, Clock::time_point now);
    void observe_classic_local_locked(const LocalFeedback& feedback, Clock::time_point now);
    bool decrease_allowed_locked(Clock::time_point now) const;
    void reduce_locked(Clock::time_point now, double factor, bool force_key_frame,
                       const char* reason);
    void publish_locked(std::uint32_t bitrate_bps, bool force_key_frame,
                        std::string reason);
    [[nodiscard]] std::chrono::milliseconds pacing_interval_locked() const;

    mutable std::mutex mutex_;
    const Policy policy_;
    std::optional<std::chrono::milliseconds> previous_rtt_;
    const std::uint32_t maximum_bitrate_bps_;
    const std::uint32_t maximum_fps_;
    const std::uint32_t minimum_bitrate_bps_;
    std::uint32_t current_bitrate_bps_;
    std::uint32_t capture_fps_;
    std::optional<Decision> pending_decision_;
    std::optional<double> baseline_rtt_ms_;
    unsigned high_rtt_samples_ = 0;
    unsigned nack_packets_ = 0;
    Clock::time_point nack_window_start_{};
    std::uint64_t previous_dropped_batches_ = 0;
    double queue_delay_ms_ = 0.0;
    double scheduler_lateness_ms_ = 0.0;
    unsigned clean_reports_ = 0;
    std::optional<Clock::time_point> last_decrease_;
    std::optional<Clock::time_point> last_increase_;
    unsigned pressure_events_ = 0;
};

} // namespace remoe
