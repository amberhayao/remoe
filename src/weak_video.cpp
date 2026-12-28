#include "weak_video.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace remoe::weak {
namespace {
using namespace std::chrono_literals;
constexpr std::size_t max_rtp = 1500;
constexpr auto lifetime = 300ms;

// V1 covers consecutive, unextended RTP packets in one AV1 temporal unit.
// XOR over zero-padded complete packets preserves marker and payload length.
#pragma pack(push, 1)
struct Header {
    std::uint32_t magic = 0x31465752;
    std::uint32_t ssrc, timestamp;
    std::uint16_t base, count, length;
};
#pragma pack(pop)

const rtc::RtpHeader* rtp(const rtc::Message& packet) {
    if (packet.type != rtc::Message::Binary || packet.size() <= sizeof(rtc::RtpHeader) ||
        packet.size() > max_rtp || packet.front() != rtc::byte{0x80}) return nullptr;
    return reinterpret_cast<const rtc::RtpHeader*>(packet.data());
}

void combine(rtc::byte* dst, const rtc::Message& packet) {
    for (std::size_t i = 0; i < packet.size(); ++i) dst[i] ^= packet[i];
}
} // namespace

std::optional<DelayReport> DelayEstimator::observe(std::uint32_t timestamp, std::size_t bytes,
                                                    Clock::time_point now) {
    // GCC-style inter-group trendline. Use the first arrival per RTP frame,
    // ignoring old timestamps and gaps caused by a stationary desktop.
    if (!last_timestamp_ || now - last_arrival_ > 500ms) {
        *this = {};
        window_ = last_arrival_ = now;
        last_timestamp_ = timestamp;
        return {};
    }
    const auto ticks = static_cast<std::int32_t>(timestamp - *last_timestamp_);
    if (ticks < 0) return {};
    bytes_ += bytes;
    if (ticks == 0) return {};
    const double arrival = std::chrono::duration<double, std::milli>(now - last_arrival_).count();
    last_arrival_ = now;
    last_timestamp_ = timestamp;
    accumulated_ += arrival - ticks / 90.0;
    smoothed_ = 0.9 * smoothed_ + 0.1 * accumulated_;
    history_.push_back({std::chrono::duration<double, std::milli>(now.time_since_epoch()).count(),
                        smoothed_});
    if (history_.size() > 20) history_.pop_front();
    if (history_.size() == 20) {
        double x = 0, y = 0;
        for (const auto& p : history_) { x += p.arrival_ms; y += p.delay_ms; }
        x /= 20;
        y /= 20;
        double covariance = 0, variance = 0;
        for (const auto& p : history_) {
            covariance += (p.arrival_ms - x) * (p.delay_ms - y);
            variance += (p.arrival_ms - x) * (p.arrival_ms - x);
        }
        const double trend = variance > 0 ? 4.0 * 20 * covariance / variance : 0;
        positive_ = trend > threshold_ ? positive_ + 1 : 0;
        if (std::abs(trend) < threshold_ + 15.0) {
            const double gain = std::abs(trend) < threshold_ ? 0.039 : 0.0087;
            threshold_ = std::clamp(threshold_ + gain * (std::abs(trend) - threshold_) *
                                    (std::min)(arrival, 25.0), 6.0, 600.0);
        }
    }
    if (now - window_ < 250ms) return {};
    const double seconds = std::chrono::duration<double>(now - window_).count();
    DelayReport result;
    result.delivered_bps = static_cast<std::uint32_t>((std::min)(1e9, bytes_ * 8.0 / seconds));
    result.overuse = positive_ >= 2;
    bytes_ = 0;
    window_ = now;
    return result;
}

rtc::binary ParitySender::push(const rtc::Message& packet, unsigned group_size) {
    const auto* h = rtp(packet);
    if (!h || group_size < 4 || group_size > 16) { count_ = 0; return {}; }
    if (!count_ || timestamp_ != h->timestamp() ||
        static_cast<std::uint16_t>(first_ + count_) != h->seqNumber()) {
        first_ = h->seqNumber();
        timestamp_ = h->timestamp();
        length_ = 0;
        count_ = 0;
        parity_.clear();
    }
    parity_.resize((std::max)(parity_.size(), sizeof(Header) + packet.size()));
    combine(parity_.data() + sizeof(Header), packet);
    length_ ^= static_cast<std::uint16_t>(packet.size());
    if (++count_ < group_size && !h->marker()) return {};
    const auto n = count_;
    count_ = 0;
    if (n < 4) return {};
    Header header;
    header.ssrc = h->ssrc();
    header.timestamp = timestamp_;
    header.base = first_;
    header.count = static_cast<std::uint16_t>(n);
    header.length = length_;
    std::memcpy(parity_.data(), &header, sizeof(header));
    return std::move(parity_);
}

rtc::message_ptr ParityReceiver::media(const rtc::message_ptr& packet, Clock::time_point now) {
    if (const auto* h = rtp(*packet)) {
        cache_[h->seqNumber() % cache_.size()] = {packet, now};
        if (!pending_.empty()) return repair(now);
    }
    return {};
}

rtc::message_ptr ParityReceiver::parity(rtc::binary packet, Clock::time_point now) {
    if (packet.size() <= sizeof(Header) + sizeof(rtc::RtpHeader) ||
        packet.size() > sizeof(Header) + max_rtp) return {};
    Header h;
    std::memcpy(&h, packet.data(), sizeof(h));
    if (h.magic != Header{}.magic || h.count < 4 || h.count > 16) return {};
    if (pending_.size() == 32) pending_.pop_front();
    pending_.push_back({std::move(packet), now + lifetime});
    return repair(now);
}

rtc::message_ptr ParityReceiver::repair(Clock::time_point now) {
    while (!pending_.empty() && pending_.front().deadline <= now) pending_.pop_front();
    for (auto it = pending_.begin(); it != pending_.end();) {
        Header h;
        std::memcpy(&h, it->data.data(), sizeof(h));
        std::size_t size = it->data.size() - sizeof(h);
        unsigned absent = 0;
        std::uint16_t missing = 0;
        const rtc::RtpHeader* reference = nullptr;
        for (unsigned i = 0; i < h.count; ++i) {
            const auto seq = static_cast<std::uint16_t>(h.base + i);
            const auto& slot = cache_[seq % cache_.size()];
            const auto* p = slot.packet ? rtp(*slot.packet) : nullptr;
            if (!p || now - slot.received > lifetime || p->seqNumber() != seq ||
                p->timestamp() != h.timestamp || p->ssrc() != h.ssrc) {
                missing = seq;
                if (++absent > 1) break;
            } else {
                if (slot.packet->size() > size) { absent = 0; break; }
                reference = p;
            }
        }
        if (absent > 1) { ++it; continue; }
        auto data = std::move(it->data);
        it = pending_.erase(it);
        if (!absent || !reference) continue;
        auto* bytes = data.data() + sizeof(h);
        for (unsigned i = 0; i < h.count; ++i) {
            const auto seq = static_cast<std::uint16_t>(h.base + i);
            if (seq == missing) continue;
            const auto& packet = *cache_[seq % cache_.size()].packet;
            combine(bytes, packet);
            h.length ^= static_cast<std::uint16_t>(packet.size());
        }
        if (h.length <= sizeof(rtc::RtpHeader) || h.length > size) continue;
        auto packet = rtc::make_message(bytes, bytes + h.length);
        const auto* recovered = rtp(*packet);
        if (!recovered || recovered->ssrc() != h.ssrc || recovered->timestamp() != h.timestamp ||
            recovered->seqNumber() != missing || recovered->payloadType() != reference->payloadType()) continue;
        cache_[missing % cache_.size()] = {packet, now};
        return packet;
    }
    return {};
}

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
Receiver::Receiver(std::shared_ptr<rtc::MediaHandler> decoder, Deliver deliver,
                   std::function<void(const DelayReport&)> report)
    : decoder_(std::move(decoder)), deliver_(std::move(deliver)),
      reports_([report = std::move(report)](const DelayReport& value) {
          report(value);
          return true;
      }, [](const auto&, const auto&) { return true; }) {}

void Receiver::incoming(rtc::message_vector& messages, const rtc::message_callback& send) {
    std::lock_guard lock(mutex_);
    const auto now = Clock::now();
    rtc::message_vector input;
    for (const auto& packet : messages) {
        // Extended/padded RTP is still valid media even if it cannot
        // participate in the v1 XOR scheme.
        input.push_back(packet);
        const auto* h = rtp(*packet);
        if (!h) continue;
        // This entire callback can run inside mbedtls_ssl_read. Even after
        // unlocking mutex_, entering SCTP here would invert SCTP -> DTLS.
        if (auto report = delay_.observe(h->timestamp(), packet->size(), now)) reports_.post(*report);
        if (auto repaired = fec_.media(packet, now)) input.push_back(std::move(repaired));
    }
    messages.clear();
    if (!input.empty()) process(input, send);
}

void Receiver::parity(rtc::binary data) {
    std::lock_guard lock(mutex_);
    if (auto packet = fec_.parity(std::move(data), Clock::now())) {
        rtc::message_vector input{std::move(packet)};
        process(input, {});
    }
}

void Receiver::process(rtc::message_vector& messages, const rtc::message_callback& send) {
    decoder_->incoming(messages, send);
    for (auto& frame : messages) {
        if (frame->frameInfo) deliver_(std::move(*frame), *frame->frameInfo);
    }
}
#endif
} // namespace remoe::weak
