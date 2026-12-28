#pragma once

#include "async_sender.h"

#include <rtc/rtc.hpp>
#include <array>
#include <mutex>
#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <span>

namespace remoe::weak {

using Clock = std::chrono::steady_clock;
inline constexpr char capability[] = "x-remoe-repair:1";
inline constexpr char label[] = "remoe-repair-v1";

// Both directions use a separate unordered, zero-retry channel. A delay
// report is a measured delivery rate and an overuse signal, not a rate cap.
#pragma pack(push, 1)
struct DelayReport {
    std::uint32_t magic = 0x31445752;
    std::uint32_t delivered_bps = 0;
    std::uint32_t overuse = 0;
};
#pragma pack(pop)

class DelayEstimator {
public:
    std::optional<DelayReport> observe(std::uint32_t timestamp, std::size_t bytes,
                                        Clock::time_point now);
private:
    struct Point { double arrival_ms, delay_ms; };
    std::deque<Point> history_;
    std::optional<std::uint32_t> last_timestamp_;
    Clock::time_point last_arrival_{}, window_{};
    std::uint64_t bytes_ = 0;
    double accumulated_ = 0, smoothed_ = 0, threshold_ = 12.5;
    unsigned positive_ = 0;
};

class ParitySender {
public:
    // Called only on the pacer thread, once per original RTP packet.
    rtc::binary push(const rtc::Message& packet, unsigned group_size);
private:
    rtc::binary parity_;
    std::uint32_t timestamp_ = 0;
    std::uint16_t first_ = 0, length_ = 0;
    unsigned count_ = 0;
};

class ParityReceiver {
public:
    rtc::message_ptr media(const rtc::message_ptr& packet, Clock::time_point now);
    rtc::message_ptr parity(rtc::binary packet, Clock::time_point now);
private:
    struct Pending { rtc::binary data; Clock::time_point deadline; };
    struct Slot { rtc::message_ptr packet; Clock::time_point received; };
    std::array<Slot, 256> cache_{};
    std::deque<Pending> pending_;
    rtc::message_ptr repair(Clock::time_point now);
};

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
// Serialize parity and RTP delivery through one depacketizer. Recovered
// packets do not enter RTCP accounting a second time.
class Receiver final : public rtc::MediaHandler {
public:
    using Deliver = std::function<void(rtc::binary, rtc::FrameInfo)>;
    Receiver(std::shared_ptr<rtc::MediaHandler> decoder, Deliver deliver,
             std::function<void(const DelayReport&)> report);
    void incoming(rtc::message_vector& messages, const rtc::message_callback& send) override;
    void parity(rtc::binary data);
    void stop_feedback() { reports_.stop(); }
private:
    void process(rtc::message_vector& messages, const rtc::message_callback& send);
    std::mutex mutex_;
    std::shared_ptr<rtc::MediaHandler> decoder_;
    Deliver deliver_;
    DelayEstimator delay_;
    ParityReceiver fec_;
    AsyncSender<DelayReport, 1> reports_;
};
#endif
} // namespace remoe::weak
