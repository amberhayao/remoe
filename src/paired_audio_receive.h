#pragma once

#include "opus_bitrate.h"

#include <rtc/rtc.hpp>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <variant>
#include <vector>

namespace remoe {

using PairedAudioFrameCallback = std::function<void(std::vector<std::uint8_t>, std::uint32_t)>;

namespace paired_audio_receive_detail {

inline constexpr int kOpusPayload = 111;
inline constexpr auto kAudioMid = "audio";
using Direction = rtc::Description::Direction;

inline rtc::Description::Audio offer(std::uint32_t bitrate) {
    rtc::Description::Audio audio(kAudioMid, Direction::RecvOnly);
    audio.addOpusCodec(kOpusPayload, opus_fmtp(bitrate));
    return audio;
}

inline std::uint32_t select_answer(rtc::Description& answer, std::uint32_t requested) {
    if (answer.type() != rtc::Description::Type::Answer) return 0;
    for (int i = 0; i < answer.mediaCount(); ++i) {
        auto entry = answer.media(i);
        const auto row = std::get_if<rtc::Description::Media*>(&entry);
        if (!row || (*row)->type() != "audio" || (*row)->mid() != kAudioMid) continue;
        auto& audio = **row;
        if (!audio.isRemoved() && (audio.direction() == Direction::SendOnly ||
                                   audio.direction() == Direction::SendRecv) &&
            audio.hasPayloadType(kOpusPayload)) {
            const auto* map = audio.rtpMap(kOpusPayload);
            if (opus_parameter_name(map->format, "opus") &&
                map->clockRate == kAudioSampleRate && map->encParams == "2") {
                const auto bitrate = opus_bitrate_from_fmtp(map->fmtps);
                if (bitrate && *bitrate <= requested) return *bitrate;
            }
        }
        // Keep the MID and m-line order, but do not reject the video answer.
        audio.setDirection(Direction::Inactive);
        audio.markRemoved();
        return 0;
    }
    return 0;
}

struct ReceiveState {
    explicit ReceiveState(PairedAudioFrameCallback callback) : on_frame(std::move(callback)) {}

    void deliver(std::span<const std::byte> bytes, std::uint32_t timestamp) const noexcept {
        if (closed.load() || !bitrate.load() || !on_frame || bytes.empty() ||
            bytes.size() > kAudioMaxPacketBytes) return;
        try {
            std::vector<std::uint8_t> packet(bytes.size());
            std::memcpy(packet.data(), bytes.data(), bytes.size());
            // Keep the original 48 kHz RTP timestamp, including its 32-bit wrap.
            if (!closed.load() && bitrate.load()) on_frame(std::move(packet), timestamp);
        } catch (...) { /* Audio delivery is optional; do not fail the media session. */ }
    }

    PairedAudioFrameCallback on_frame;
    std::atomic_uint32_t bitrate{0};
    std::atomic_bool closed{false};
};

inline std::shared_ptr<rtc::OpusRtpDepacketizer> make_depacketizer() {
    auto depacketizer = std::make_shared<rtc::OpusRtpDepacketizer>();
    depacketizer->addToChain(std::make_shared<rtc::RtcpReceivingSession>());
    return depacketizer;
}

} // namespace paired_audio_receive_detail

// Instantiate only for an explicitly enabled offerer, before SDP generation.
// PeerConnection owns the negotiation; this owns only the optional audio track.
class PairedAudioReceive final {
public:
    PairedAudioReceive(rtc::PeerConnection& peer, std::uint32_t bitrate,
                       PairedAudioFrameCallback callback) noexcept : requested_(bitrate) {
        if (!callback || !valid_opus_bitrate(bitrate)) return;
        using namespace paired_audio_receive_detail;
        try {
            const auto state = std::make_shared<ReceiveState>(std::move(callback));
            auto depacketizer = make_depacketizer();
            track_ = peer.addTrack(offer(bitrate));
            track_->setMediaHandler(std::move(depacketizer));
            const std::weak_ptr<ReceiveState> weak = state;
            track_->onFrame([weak](rtc::binary data, rtc::FrameInfo info) {
                if (const auto receive = weak.lock()) receive->deliver(data, info.timestamp);
            });
            const auto stop = [weak] {
                if (const auto receive = weak.lock()) receive->closed.store(true);
            };
            track_->onClosed(stop);
            track_->onError([stop](std::string) { stop(); });
            state_ = state;
        } catch (...) {
            // If addTrack succeeded, keep its m-line but withdraw the local track.
            if (track_) {
                try {
                    auto inactive = track_->description();
                    inactive.setDirection(Direction::Inactive);
                    inactive.markRemoved();
                    track_->setDescription(std::move(inactive));
                } catch (...) {}
            }
            disable();
        }
    }

    ~PairedAudioReceive() { disable(); }
    PairedAudioReceive(const PairedAudioReceive&) = delete;
    PairedAudioReceive& operator=(const PairedAudioReceive&) = delete;

    // Call before applying the answer to PeerConnection. Missing audio leaves video intact.
    void accept_answer(rtc::Description& answer) noexcept {
        if (!state_ || state_->closed.load() || answer.type() != rtc::Description::Type::Answer) return;
        state_->bitrate.store(0);
        try {
            state_->bitrate.store(paired_audio_receive_detail::select_answer(answer, requested_));
        } catch (...) { /* A failure only disables audio. */ }
    }

    [[nodiscard]] std::uint32_t negotiated_bitrate() const noexcept {
        return state_ && !state_->closed.load() ? state_->bitrate.load() : 0;
    }

    void disable() noexcept {
        if (state_) state_->closed.store(true);
        if (track_) {
            try { track_->close(); } catch (...) {}
        }
    }

private:
    const std::uint32_t requested_;
    std::shared_ptr<paired_audio_receive_detail::ReceiveState> state_;
    std::shared_ptr<rtc::Track> track_;
};

} // namespace remoe
