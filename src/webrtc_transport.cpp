#include "webrtc_transport.h"
#include "av1_rtp_receiver.h"
#include "weak_video.h"
#include "adaptive_resolution.h"
#include "protocol.h"

#include <rtc/rtc.hpp>
#include <rtc/h265rtpdepacketizer.hpp>
#include <rtc/h265rtppacketizer.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <mutex>
#include <queue>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifndef REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
#define REMOE_ENABLE_NATIVE_VIDEO_RECEIVER 0
#endif

#ifdef _WIN32
#include <Windows.h>
#include <mmsystem.h>
#endif

namespace remoe {
namespace {

WebRtcTransport::State to_public_state(rtc::PeerConnection::State state) noexcept {
    switch (state) {
    case rtc::PeerConnection::State::New: return WebRtcTransport::State::New;
    case rtc::PeerConnection::State::Connecting: return WebRtcTransport::State::Connecting;
    case rtc::PeerConnection::State::Connected: return WebRtcTransport::State::Connected;
    case rtc::PeerConnection::State::Disconnected: return WebRtcTransport::State::Disconnected;
    case rtc::PeerConnection::State::Failed: return WebRtcTransport::State::Failed;
    case rtc::PeerConnection::State::Closed: return WebRtcTransport::State::Closed;
    }
    return WebRtcTransport::State::Failed;
}

WebRtcTransport::IceState to_public_ice_state(rtc::PeerConnection::IceState state) noexcept {
    switch (state) {
    case rtc::PeerConnection::IceState::New: return WebRtcTransport::IceState::New;
    case rtc::PeerConnection::IceState::Checking: return WebRtcTransport::IceState::Checking;
    case rtc::PeerConnection::IceState::Connected: return WebRtcTransport::IceState::Connected;
    case rtc::PeerConnection::IceState::Completed: return WebRtcTransport::IceState::Completed;
    case rtc::PeerConnection::IceState::Failed: return WebRtcTransport::IceState::Failed;
    case rtc::PeerConnection::IceState::Disconnected: return WebRtcTransport::IceState::Disconnected;
    case rtc::PeerConnection::IceState::Closed: return WebRtcTransport::IceState::Closed;
    }
    return WebRtcTransport::IceState::Failed;
}

WebRtcTransport::GatheringState to_public_gathering_state(
    rtc::PeerConnection::GatheringState state) noexcept {
    switch (state) {
    case rtc::PeerConnection::GatheringState::New: return WebRtcTransport::GatheringState::New;
    case rtc::PeerConnection::GatheringState::InProgress:
        return WebRtcTransport::GatheringState::InProgress;
    case rtc::PeerConnection::GatheringState::Complete:
        return WebRtcTransport::GatheringState::Complete;
    }
    return WebRtcTransport::GatheringState::New;
}

WebRtcTransport::IceCandidate to_public_candidate(const rtc::Candidate& candidate) {
    return {std::string(candidate), candidate.mid()};
}

std::string upper_ascii(std::string value) {
    for (char& character : value) {
        character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    }
    return value;
}

constexpr char kNativeVideoCodecsAttribute[] = "x-remoe-video-codecs:1";

std::optional<std::uint8_t> find_payload_type(
    const rtc::Description::Media& media, WebRtcTransport::VideoCodec codec) {
    const auto expected = video_codec_name(codec);
    for (const int payload_type : media.payloadTypes()) {
        const auto* map = media.rtpMap(payload_type);
        if (map && upper_ascii(map->format) == expected && payload_type >= 0 &&
            payload_type <= (std::numeric_limits<std::uint8_t>::max)()) {
            return static_cast<std::uint8_t>(payload_type);
        }
    }
    return std::nullopt;
}

std::string_view fmtp_param(const rtc::Description::Media::RtpMap& map, std::string_view key) {
    for (std::string_view line : map.fmtps) {
        while (!line.empty()) {
            const auto next = line.find(';');
            const auto pair = line.substr(0, next);
            const auto first = pair.find_first_not_of(" \t");
            if (first != std::string_view::npos && pair.substr(first).starts_with(key)) {
                const auto value = pair.substr(first + key.size());
                return value.substr(0, value.find_last_not_of(" \t") + 1);
            }
            if (next == std::string_view::npos) break;
            line.remove_prefix(next + 1);
        }
    }
    return {};
}

bool compatible_native_payload(const rtc::Description::Media::RtpMap& map, VideoCodec codec) {
    if (map.clockRate != 90000 || !map.encParams.empty() ||
        upper_ascii(map.format) != video_codec_name(codec)) return false;
    if (codec == VideoCodec::H264) {
        // The native packetizer uses FU-A and sends constrained baseline.
        const auto profile = upper_ascii(std::string(fmtp_param(map, "profile-level-id=")));
        return fmtp_param(map, "packetization-mode=") == "1" && profile.size() == 6 &&
            profile.find_first_not_of("0123456789ABCDEF") == std::string::npos &&
            (profile.starts_with("42C") || profile.starts_with("42D") ||
             profile.starts_with("42E") || profile.starts_with("42F"));
    }
    if (codec == VideoCodec::H265) {
        const auto profile = fmtp_param(map, "profile-id=");
        const auto don_diff = fmtp_param(map, "sprop-max-don-diff=");
        const auto tx_mode = fmtp_param(map, "tx-mode=");
        return (profile.empty() || profile == "1") && (don_diff.empty() || don_diff == "0") &&
            (tx_mode.empty() || upper_ascii(std::string(tx_mode)) == "SRST");
    }
    const auto profile = fmtp_param(map, "profile=");
    return profile.empty() || profile == "0";
}

struct VideoPayload {
    VideoCodec codec;
    std::uint8_t payload_type;
};

std::optional<VideoPayload> pick_native_video(const rtc::Description::Media& media,
                                             const std::vector<VideoCodec>& codecs) {
    for (const int pt : media.payloadTypes()) {
        if (pt < 96 || pt > 127) continue;
        const auto* map = media.rtpMap(pt);
        for (const auto codec : codecs) {
            if (map && compatible_native_payload(*map, codec))
                return VideoPayload{codec, static_cast<std::uint8_t>(pt)};
        }
    }
    return std::nullopt;
}

std::uint32_t random_ssrc() {
    std::random_device random;
    std::uint32_t value = 0;
    while (value == 0) {
        value = (static_cast<std::uint32_t>(random()) << 16) ^
                static_cast<std::uint32_t>(random());
    }
    return value;
}

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
bool annex_b_is_key_frame(VideoCodec codec, std::span<const std::uint8_t> frame) noexcept {
    for (std::size_t index = 0; index + 4 < frame.size(); ++index) {
        std::size_t header = std::string_view::npos;
        if (frame[index] == 0 && frame[index + 1] == 0 && frame[index + 2] == 1) {
            header = index + 3;
        } else if (index + 4 < frame.size() && frame[index] == 0 &&
                   frame[index + 1] == 0 && frame[index + 2] == 0 &&
                   frame[index + 3] == 1) {
            header = index + 4;
        }
        if (header == std::string_view::npos || header >= frame.size()) continue;
        if (codec == VideoCodec::H264 && (frame[header] & 0x1fu) == 5) return true;
        if (codec == VideoCodec::H265 && header + 1 < frame.size()) {
            const auto type = (frame[header] >> 1) & 0x3fu;
            if (type >= 16 && type <= 21) return true;
        }
    }
    return false;
}

bool av1_has_sequence_header(std::span<const std::uint8_t> frame) noexcept {
    return !av1_sequence_header(frame).empty();
}

bool encoded_key_frame(WebRtcTransport::VideoCodec codec,
                       std::span<const std::uint8_t> frame) noexcept {
    return codec == VideoCodec::AV1 ? av1_has_sequence_header(frame) : annex_b_is_key_frame(codec, frame);
}

// libdatachannel 0.24 has an AV1 RTP packetizer but no matching depacketizer.
// This implements the AOMedia AV1 RTP Payload Format v1.0 aggregation/fragment
// reassembly and restores the
// OBU size fields expected by the existing oneVPL decoder.
class Av1RtpDepacketizer final : public rtc::VideoRtpDepacketizer {
public:
    Av1RtpDepacketizer(std::function<void()> request_keyframe,
                       std::function<void(std::string)> diagnostic)
        : request_keyframe_(std::move(request_keyframe)),
          diagnostic_(std::move(diagnostic)) {}

private:
    struct BufferedFrame {
        message_buffer packets;
        std::optional<std::uint16_t> first_sequence;
        std::optional<std::uint16_t> last_sequence;
        std::chrono::steady_clock::time_point first_seen;
        std::chrono::steady_clock::time_point last_nack{};
        unsigned nack_rounds = 0;
        std::uint32_t ssrc = 0;
        bool key_frame = false;
    };

    static constexpr std::size_t kMaxBufferedFrames = 12;
    static constexpr auto kMaxReorderDelay = std::chrono::milliseconds(300);
    static constexpr auto kNackInterval = std::chrono::milliseconds(30);
    static constexpr unsigned kMaxNackRounds = 4;
    static constexpr std::size_t kMaxRetransmitsPerRound = 64;
    static constexpr auto kPliInterval = std::chrono::milliseconds(500);
    static constexpr auto kLossDiagnosticInterval = std::chrono::seconds(1);
    static constexpr std::size_t kMaxNackSequenceSpan = 8192;

    static bool read_leb128(std::span<const rtc::byte> bytes, std::size_t& offset,
                            std::size_t& value) {
        value = 0;
        for (unsigned index = 0; index < 8 && offset < bytes.size(); ++index) {
            const auto current = std::to_integer<std::uint8_t>(bytes[offset++]);
            if (index >= sizeof(std::size_t) && (current & 0x7fu) != 0) return false;
            if (index * 7 < sizeof(std::size_t) * 8) {
                value |= static_cast<std::size_t>(current & 0x7fu) << (index * 7);
            }
            if ((current & 0x80u) == 0) return true;
        }
        return false;
    }

    static void append_leb128(rtc::binary& output, std::size_t value) {
        do {
            std::uint8_t current = static_cast<std::uint8_t>(value & 0x7fu);
            value >>= 7;
            if (value != 0) current |= 0x80u;
            output.push_back(static_cast<rtc::byte>(current));
        } while (value != 0);
    }

    static bool append_obu_with_size(rtc::binary& frame, const rtc::binary& obu) {
        if (obu.empty()) return false;
        const auto header = std::to_integer<std::uint8_t>(obu.front());
        const std::size_t header_size = (header & 0x04u) != 0 ? 2 : 1;
        if (obu.size() < header_size) return false;
        frame.push_back(static_cast<rtc::byte>(header | 0x02u));
        if (header_size == 2) frame.push_back(obu[1]);
        append_leb128(frame, obu.size() - header_size);
        frame.insert(frame.end(), obu.begin() + static_cast<std::ptrdiff_t>(header_size),
                     obu.end());
        return true;
    }

    static bool packet_payload(const rtc::message_ptr& packet,
                               const rtc::RtpHeader*& rtp,
                               std::span<const rtc::byte>& payload) {
        if (!packet || packet->size() < sizeof(rtc::RtpHeader)) return false;
        rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
        const std::size_t header_size = rtp->getSize() + rtp->getExtensionHeaderSize();
        const std::size_t padding_size = rtp->padding()
            ? std::to_integer<std::uint8_t>(packet->back()) : 0;
        if (packet->size() <= header_size + padding_size) return false;
        payload = std::span<const rtc::byte>(
            packet->data() + header_size,
            packet->size() - header_size - padding_size);
        return !payload.empty();
    }

    static bool complete(const BufferedFrame& frame) {
        if (!frame.first_sequence || !frame.last_sequence) return false;
        const std::size_t expected =
            static_cast<std::uint16_t>(*frame.last_sequence - *frame.first_sequence) + 1u;
        if (frame.packets.size() != expected) return false;
        std::uint16_t sequence = *frame.first_sequence;
        for (const auto& packet : frame.packets) {
            const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
            if (rtp->seqNumber() != sequence++) return false;
        }
        return true;
    }

    void request_recovery() {
        waiting_for_key_frame_ = true;
        const auto now = std::chrono::steady_clock::now();
        if (last_pli_ != std::chrono::steady_clock::time_point{} &&
            now - last_pli_ < kPliInterval) return;
        last_pli_ = now;
        diagnose("AV1 recovery requested: sending RTCP PLI");
        if (request_keyframe_) request_keyframe_();
    }

    void diagnose(std::string message) const noexcept {
        if (!diagnostic_) return;
        try {
            diagnostic_(std::move(message));
        } catch (...) {
        }
    }

    void diagnose_packet_loss(std::string message) {
        const auto now = std::chrono::steady_clock::now();
        if (last_loss_diagnostic_ != std::chrono::steady_clock::time_point{} &&
            now - last_loss_diagnostic_ < kLossDiagnosticInterval) {
            ++suppressed_loss_diagnostics_;
            return;
        }
        if (suppressed_loss_diagnostics_ != 0) {
            message += "; suppressed_events=" +
                std::to_string(suppressed_loss_diagnostics_);
            suppressed_loss_diagnostics_ = 0;
        }
        last_loss_diagnostic_ = now;
        diagnose(std::move(message));
    }

    void retire_front(bool lost) {
        if (frame_order_.empty()) return;
        const std::uint32_t timestamp = frame_order_.front();
        frame_order_.pop_front();
        if (const auto found = frames_.find(timestamp); found != frames_.end()) {
            if (lost) {
                const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - found->second.first_seen).count();
                diagnose_packet_loss("Dropping incomplete AV1 RTP frame: timestamp=" +
                    std::to_string(timestamp) + ", packets=" +
                    std::to_string(found->second.packets.size()) + ", age_ms=" +
                    std::to_string(age_ms) + ", first=" +
                    (found->second.first_sequence
                        ? std::to_string(*found->second.first_sequence) : "unknown") +
                    ", last=" + (found->second.last_sequence
                        ? std::to_string(*found->second.last_sequence) : "unknown"));
            }
            if (found->second.last_sequence) {
                next_frame_sequence_ = static_cast<std::uint16_t>(
                    *found->second.last_sequence + 1u);
            } else {
                next_frame_sequence_.reset();
            }
            frames_.erase(found);
        }
        last_retired_timestamp_ = timestamp;
        last_retired_at_ = std::chrono::steady_clock::now();
        if (lost) request_recovery();
    }

    void send_missing_nacks(BufferedFrame& frame,
                            const rtc::message_callback& send) {
        if (!send || !frame.first_sequence || frame.nack_rounds >= kMaxNackRounds) return;
        auto end = frame.last_sequence;
        // A missing marker is itself recoverable. The next timestamp gives an
        // upper bound for NACKs, never permission to decode without a marker.
        if (!end && frame_order_.size() > 1) {
            const auto& next = frames_.at(frame_order_[1]);
            const auto* first = reinterpret_cast<const rtc::RtpHeader*>(
                (*next.packets.begin())->data());
            end = static_cast<std::uint16_t>(first->seqNumber() - 1u);
        }
        if (!end) return;
        const auto now = std::chrono::steady_clock::now();
        if (frame.last_nack != std::chrono::steady_clock::time_point{} &&
            now - frame.last_nack < kNackInterval * frame.nack_rounds) return;

        std::unordered_set<std::uint16_t> received;
        received.reserve(frame.packets.size());
        for (const auto& packet : frame.packets) {
            const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
            received.insert(rtp->seqNumber());
        }
        // RFC 4585 Generic NACK: one PID plus 16 following bits per field.
        struct Gap { std::uint16_t pid, mask; };
        std::vector<Gap> gaps;
        std::size_t missing = 0;
        std::uint16_t sequence = *frame.first_sequence;
        const std::size_t expected =
            static_cast<std::uint16_t>(*end - sequence) + 1u;
        if (expected > kMaxNackSequenceSpan) {
            diagnose_packet_loss("Ignoring implausible AV1 RTP sequence span: packets=" +
                std::to_string(frame.packets.size()) + ", span=" +
                std::to_string(expected));
            request_recovery();
            return;
        }
        // The peer's NACK responder retransmits immediately, outside the
        // video pacer. Bound packets requested, not just RTCP field count.
        for (std::size_t index = 0; index < expected && missing < kMaxRetransmitsPerRound;
             ++index, ++sequence) {
            if (received.contains(sequence)) continue;
            ++missing;
            const auto distance = gaps.empty() ? 0u :
                static_cast<std::uint16_t>(sequence - gaps.back().pid);
            if (!distance || distance > 16) gaps.push_back({sequence, 0});
            else gaps.back().mask |= static_cast<std::uint16_t>(1u << (distance - 1));
        }
        if (gaps.empty()) return;
        ++frame.nack_rounds;
        frame.last_nack = now;
        diagnose_packet_loss("AV1 RTP gap: timestamp=" + std::to_string(
            reinterpret_cast<const rtc::RtpHeader*>((*frame.packets.begin())->data())->timestamp()) +
            ", received=" + std::to_string(frame.packets.size()) +
            ", requested=" + std::to_string(missing) + ", sending NACK");

        const auto count = static_cast<unsigned int>(gaps.size());
        auto message = rtc::make_message(rtc::RtcpNack::Size(count), rtc::Message::Control);
        auto* nack = reinterpret_cast<rtc::RtcpNack*>(message->data());
        nack->preparePacket(frame.ssrc, count);
        for (unsigned int index = 0; index < count; ++index) {
            nack->parts[index].setPid(gaps[index].pid);
            nack->parts[index].setBlp(gaps[index].mask);
        }
        send(std::move(message));
    }

    void drain_ready(rtc::message_vector& output,
                     const rtc::message_callback& send) {
        const auto now = std::chrono::steady_clock::now();
        while (!frame_order_.empty()) {
            auto found = frames_.find(frame_order_.front());
            if (found == frames_.end()) {
                frame_order_.pop_front();
                continue;
            }
            BufferedFrame& frame = found->second;
            // Only the head can inherit the last retired marker. Frames queued
            // during repair must not inherit the same stale sequence number.
            if (!frame.key_frame && next_frame_sequence_) frame.first_sequence = next_frame_sequence_;
            if (!complete(frame)) {
                if (frames_.size() <= kMaxBufferedFrames &&
                    now - frame.first_seen <= kMaxReorderDelay) {
                    send_missing_nacks(frame, send);
                    break;
                }
                retire_front(true);
                continue;
            }

            if (waiting_for_key_frame_ && !frame.key_frame) {
                ++suppressed_frames_;
                retire_front(false);
                continue;
            }
            auto message = reassemble(frame.packets);
            if (!message) {
                retire_front(true);
                continue;
            }
            if (frame.key_frame) {
                std::size_t packet_bytes = 0;
                for (const auto& packet : frame.packets) packet_bytes += packet->size();
                diagnose("Complete AV1 key frame: packets=" +
                    std::to_string(frame.packets.size()) + ", rtp_bytes=" +
                    std::to_string(packet_bytes) + ", suppressed_delta_frames=" +
                    std::to_string(suppressed_frames_));
                suppressed_frames_ = 0;
                waiting_for_key_frame_ = false;
            }
            output.push_back(std::move(message));
            retire_front(false);
        }
    }

    void incoming(rtc::message_vector& messages,
                  const rtc::message_callback& send) override {
        // libdatachannel may dispatch packets belonging to one track from
        // several receive threads. This handler owns mutable frame assembly
        // state, so preserve packet callback order and prevent container races.
        std::lock_guard incoming_lock(incoming_mutex_);
        rtc::message_vector output;
        for (auto& message : messages) {
            if (message->type == rtc::Message::Control) {
                output.push_back(std::move(message));
                continue;
            }

            const rtc::RtpHeader* rtp = nullptr;
            std::span<const rtc::byte> payload;
            if (!packet_payload(message, rtp, payload)) {
                request_recovery();
                continue;
            }
            const std::uint32_t timestamp = rtp->timestamp();
            // Includes previously unseen timestamps overtaken by a recovery IDR.
            // Limit the comparison horizon: a static desktop can be idle
            // longer than half the 90 kHz timestamp space.
            if (last_retired_timestamp_ &&
                std::chrono::steady_clock::now() - last_retired_at_ < std::chrono::seconds(10) &&
                static_cast<std::int32_t>(timestamp - *last_retired_timestamp_) <= 0) continue;

            auto [found, inserted] = frames_.try_emplace(timestamp);
            BufferedFrame& frame = found->second;
            if (inserted) {
                frame.first_seen = std::chrono::steady_clock::now();
                frame.ssrc = rtp->ssrc();
                const auto position = std::find_if(frame_order_.begin(), frame_order_.end(),
                    [timestamp](std::uint32_t other) {
                        return static_cast<std::int32_t>(timestamp - other) < 0;
                    });
                frame_order_.insert(position, timestamp);
            }
            const std::uint8_t aggregation = std::to_integer<std::uint8_t>(payload.front());
            const bool starts_obu = (aggregation & 0x80u) == 0;
            const bool starts_sequence = (aggregation & 0x08u) != 0;
            // Z=0 means "not a continuation of the previous OBU", not
            // "first packet of the temporal unit". A temporal unit may contain
            // several OBUs, so never overwrite an established frame boundary.
            if (starts_sequence || (!frame.first_sequence && starts_obu)) {
                frame.first_sequence = rtp->seqNumber();
            }
            if (starts_sequence) frame.key_frame = true;
            if (rtp->marker()) frame.last_sequence = rtp->seqNumber();
            frame.packets.insert(std::move(message));
            // A fresh complete random-access frame supersedes missing history.
            // Do not wait 300 ms or solicit an extra IDR for obsolete packets.
            if (frame.key_frame && frame.last_sequence && complete(frame)) {
                while (frame_order_.front() != timestamp) retire_front(false);
            }
        }
        drain_ready(output, send);
        messages.swap(output);
    }

    rtc::message_ptr reassemble(message_buffer& buffer) override {
        if (buffer.empty()) return nullptr;
        const auto first = *buffer.begin();
        const auto* first_header = reinterpret_cast<const rtc::RtpHeader*>(first->data());
        const std::uint8_t payload_type = first_header->payloadType();
        const std::uint32_t timestamp = first_header->timestamp();
        std::uint16_t expected_sequence = first_header->seqNumber();
        // The AOMedia AV1 RTP payload format requires Temporal Delimiter OBUs
        // to be removed before RTP
        // packetization. Restore one at the start of every reassembled temporal
        // unit: the native oneVPL decoder consumes low-overhead AV1 bitstreams
        // and relies on this boundary when complete frames are submitted.
        rtc::binary frame = {
            static_cast<rtc::byte>(0x12),
            static_cast<rtc::byte>(0x00),
        };
        rtc::binary partial_obu;
        bool has_partial_obu = false;

        for (const auto& packet : buffer) {
            const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
            if (rtp->seqNumber() != expected_sequence++) return nullptr;
            const std::size_t header_size = rtp->getSize() + rtp->getExtensionHeaderSize();
            const std::size_t padding_size = rtp->padding()
                ? std::to_integer<std::uint8_t>(packet->back()) : 0;
            if (packet->size() <= header_size + padding_size) return nullptr;

            const std::span<const rtc::byte> payload(
                packet->data() + header_size,
                packet->size() - header_size - padding_size);
            const std::uint8_t aggregation = std::to_integer<std::uint8_t>(payload[0]);
            const bool continues_previous = (aggregation & 0x80u) != 0;
            const bool continues_next = (aggregation & 0x40u) != 0;
            const unsigned obu_count = (aggregation >> 4) & 0x03u;
            std::size_t offset = 1;
            std::vector<std::span<const rtc::byte>> elements;

            if (obu_count == 0) {
                while (offset < payload.size()) {
                    std::size_t length = 0;
                    if (!read_leb128(payload, offset, length) ||
                        length > payload.size() - offset) return nullptr;
                    elements.emplace_back(payload.data() + offset, length);
                    offset += length;
                }
            } else {
                elements.reserve(obu_count);
                for (unsigned index = 0; index < obu_count; ++index) {
                    std::size_t length = payload.size() - offset;
                    if (index + 1 < obu_count &&
                        (!read_leb128(payload, offset, length) ||
                         length > payload.size() - offset)) return nullptr;
                    elements.emplace_back(payload.data() + offset, length);
                    offset += length;
                }
                if (offset != payload.size()) return nullptr;
            }
            if (elements.empty()) return nullptr;

            for (std::size_t index = 0; index < elements.size(); ++index) {
                const bool continuation = index == 0 && continues_previous;
                const bool fragmented = index + 1 == elements.size() && continues_next;
                const auto element = elements[index];
                if (continuation) {
                    if (!has_partial_obu) return nullptr;
                    partial_obu.insert(partial_obu.end(), element.begin(), element.end());
                } else {
                    if (has_partial_obu) return nullptr;
                    partial_obu.assign(element.begin(), element.end());
                }
                has_partial_obu = fragmented;
                if (!fragmented) {
                    if (!append_obu_with_size(frame, partial_obu)) return nullptr;
                    partial_obu.clear();
                }
            }
        }
        if (has_partial_obu || frame.size() == 2) return nullptr;
        return rtc::make_message(std::move(frame), createFrameInfo(timestamp, payload_type));
    }

    std::function<void()> request_keyframe_;
    std::function<void(std::string)> diagnostic_;
    std::mutex incoming_mutex_;
    std::unordered_map<std::uint32_t, BufferedFrame> frames_;
    std::deque<std::uint32_t> frame_order_;
    std::optional<std::uint32_t> last_retired_timestamp_;
    std::chrono::steady_clock::time_point last_retired_at_{};
    std::optional<std::uint16_t> next_frame_sequence_;
    std::chrono::steady_clock::time_point last_pli_{};
    std::chrono::steady_clock::time_point last_loss_diagnostic_{};
    bool waiting_for_key_frame_ = false;
    std::size_t suppressed_frames_ = 0;
    std::size_t suppressed_loss_diagnostics_ = 0;
};
#endif

template <typename Callback, typename... Args>
void invoke_callback(const Callback& callback, Args&&... args) noexcept {
    if (!callback) return;
    try {
        callback(std::forward<Args>(args)...);
    } catch (...) {
        // Never allow application exceptions to cross a libdatachannel thread.
    }
}

class RtcpFeedbackObserver final : public rtc::MediaHandler {
public:
    explicit RtcpFeedbackObserver(
        std::function<void(WebRtcTransport::VideoFeedback)> callback)
        : callback_(std::move(callback)) {}

    void incoming(rtc::message_vector& messages,
                  const rtc::message_callback&) override {
        for (const auto& message : messages) {
            if (!message || message->type != rtc::Message::Control) continue;
            WebRtcTransport::VideoFeedback feedback;
            bool has_feedback = false;
            std::size_t offset = 0;
            while (offset + sizeof(rtc::RtcpHeader) <= message->size()) {
                const auto* header = reinterpret_cast<const rtc::RtcpHeader*>(
                    message->data() + offset);
                const std::size_t length = header->lengthInBytes();
                if (length < sizeof(rtc::RtcpHeader) ||
                    offset + length > message->size()) break;

                if (header->payloadType() == 201 &&
                    length >= rtc::RtcpRr::SizeWithReportBlocks(0)) {
                    feedback.receiver_report = true;
                    const auto* report = reinterpret_cast<const rtc::RtcpRr*>(header);
                    for (int index = 0; index < header->reportCount(); ++index) {
                        if (const auto* block = report->getReportBlock(index)) {
                            // libdatachannel 0.24.5 masks one too few bits in
                            // getFractionLost(). The network-order field always
                            // stores the fraction in its first wire byte.
                            const auto* packed_loss = reinterpret_cast<const std::uint8_t*>(
                                &block->_fractionLostAndPacketsLost);
                            feedback.loss_fraction = (std::max)(
                                feedback.loss_fraction,
                                static_cast<double>(packed_loss[0]) / 256.0);
                            feedback.cumulative_packets_lost = (std::max)(
                                feedback.cumulative_packets_lost,
                                block->getPacketsLostCount());
                            feedback.jitter = (std::max)(feedback.jitter, block->jitter());
                            has_feedback = true;
                        }
                    }
                } else if (header->payloadType() == 205 &&
                           header->reportCount() == 1 &&
                           length >= rtc::RtcpNack::Size(1)) {
                    auto* nack = reinterpret_cast<rtc::RtcpNack*>(
                        const_cast<rtc::RtcpHeader*>(header));
                    const unsigned count = nack->getSeqNoCount();
                    for (unsigned index = 0; index < count; ++index) {
                        feedback.nack_packets += 1u +
                            static_cast<std::uint32_t>(std::popcount(nack->parts[index].blp()));
                    }
                    has_feedback = true;
                }
                offset += length;
            }
            if (has_feedback) invoke_callback(callback_, feedback);
        }
    }

private:
    std::function<void(WebRtcTransport::VideoFeedback)> callback_;
};

// This state can outlive Impl while the pacer drains. Only its pacer thread
// touches the XOR accumulator. Stop protecting on congestion or backpressure.
struct RepairLink {
    std::atomic<std::shared_ptr<rtc::DataChannel>> channel;
    std::atomic<std::int64_t> protect_until{0}, suppress_until{0};
    std::atomic<std::uint64_t> sent{0}, received{0};
    std::atomic<unsigned> group{12};
    weak::ParitySender parity;

    static std::int64_t now_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void observe(const WebRtcTransport::VideoFeedback& feedback) {
        if (feedback.delay_overuse || feedback.loss_fraction >= 0.05 || feedback.nack_packets >= 8) {
            suppress_until = now_ms() + 2000;
        } else if (feedback.loss_fraction >= 0.003 || feedback.nack_packets) {
            group = feedback.loss_fraction >= 0.015 || feedback.nack_packets >= 3 ? 8u : 12u;
            protect_until = now_ms() + 5000;
        }
    }

    std::size_t protect(const rtc::Message& packet) noexcept {
        try {
            const auto now = now_ms();
            if (now >= protect_until || now < suppress_until) return 0;
            const auto link = channel.load();
            if (!link || !link->isOpen() || link->bufferedAmount() > 8192) return 0;
            auto data = parity.push(packet, group.load());
            const auto size = data.size();
            if (size) {
                (void)link->send(std::move(data));
                ++sent;
            }
            return size;
        } catch (...) { return 0; }
    }
};

class AdaptivePacingHandler final : public rtc::MediaHandler {
public:
    AdaptivePacingHandler(std::uint64_t bitrate_bps,
                          std::chrono::milliseconds interval,
                          std::shared_ptr<RepairLink> repair, std::function<void()> overflow_callback)
        : bitrate_bps_(bitrate_bps), interval_(sanitize_interval(interval)),
          repair_(std::move(repair)), overflow_callback_(std::move(overflow_callback)),
          last_budget_update_(std::chrono::steady_clock::now()),
          timer_resolution_acquired_(timeBeginPeriod(1) == TIMERR_NOERROR),
          worker_([this] { run(); }) {}

    ~AdaptivePacingHandler() override {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_all();
        if (worker_.joinable()) worker_.join();
        if (timer_resolution_acquired_) timeEndPeriod(1);
    }

    void outgoing(rtc::message_vector& messages,
                  const rtc::message_callback& send) override {
        rtc::message_vector control;
        std::vector<QueuedPacket> incoming;
        std::size_t incoming_bytes = 0;
        const auto now = std::chrono::steady_clock::now();
        for (auto& message : messages) {
            if (!message) continue;
            if (message->type == rtc::Message::Control) {
                control.push_back(std::move(message));
            } else {
                incoming_bytes += message->size();
                incoming.push_back({std::move(message), now});
            }
        }
        messages.clear();

        bool overflow = false;
        {
            std::lock_guard lock(mutex_);
            send_ = send;
            const std::size_t limit = queue_limit_bytes_locked();
            // A fixed-quality AV1 access unit can legitimately be larger than
            // the nominal 100 ms queue budget. Always admit one complete frame
            // into an empty queue; rejecting it guarantees a sequence gap and
            // often starts a PLI/IDR feedback loop.
            if (!incoming.empty() && !queue_.empty() &&
                queued_bytes_ + incoming_bytes > limit) {
                ++dropped_batches_;
                dropped_packets_ += incoming.size();
                overflow = true;
            } else {
                for (auto& packet : incoming) queue_.push(std::move(packet));
                queued_bytes_ += incoming_bytes;
            }
        }
        changed_.notify_all();
        for (auto& message : control) {
            try {
                send(message);
            } catch (...) {
                // The track may close between handler dispatch and transportSend().
            }
        }
        if (overflow) invoke_callback(overflow_callback_);
    }

    void update(std::uint64_t bitrate_bps, std::chrono::milliseconds interval) {
        if (bitrate_bps == 0) return;
        {
            std::lock_guard lock(mutex_);
            bitrate_bps_ = bitrate_bps;
            interval_ = sanitize_interval(interval);
            // Do not carry a large budget from an earlier, faster setting.
            budget_bytes_ = (std::min)(budget_bytes_, maximum_batch_bytes_locked());
        }
        changed_.notify_all();
    }

    [[nodiscard]] WebRtcTransport::VideoPacingStatistics statistics() const {
        std::lock_guard lock(mutex_);
        WebRtcTransport::VideoPacingStatistics result;
        result.pacing_bitrate_bps = bitrate_bps_;
        result.pacing_interval = interval_;
        result.queued_bytes = queued_bytes_;
        result.queued_packets = queue_.size();
        result.queue_delay_ms = queue_.empty() ? 0.0 :
            (std::max)(0.0, std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - queue_.front().queued_at).count());
        result.scheduler_lateness_ms = scheduler_lateness_ms_;
        result.dropped_batches = dropped_batches_;
        result.dropped_packets = dropped_packets_;
        return result;
    }

private:
    struct QueuedPacket {
        rtc::message_ptr message;
        std::chrono::steady_clock::time_point queued_at;
    };

    static std::chrono::milliseconds sanitize_interval(
        std::chrono::milliseconds interval) {
        if (interval <= std::chrono::milliseconds(2)) return std::chrono::milliseconds(2);
        if (interval <= std::chrono::milliseconds(3)) return std::chrono::milliseconds(3);
        return std::chrono::milliseconds(5);
    }

    [[nodiscard]] double bytes_per_second_locked() const {
        return static_cast<double>(bitrate_bps_) / 8.0;
    }

    [[nodiscard]] double maximum_batch_bytes_locked() const {
        // One interval of media plus one IPv6-safe RTP packet. This keeps the
        // burst proportional to the selected interval instead of silently
        // imposing a 16 Mbps ceiling when the interval is 5 ms.
        const double interval_bytes = bytes_per_second_locked() *
            std::chrono::duration<double>(interval_).count();
        return (std::clamp)(interval_bytes + 1'280.0,
                            2.0 * 1'280.0, 32.0 * 1'280.0);
    }

    [[nodiscard]] double maximum_budget_bytes_locked() const {
        // Preserve credit across a short scheduler stall, then drain it using
        // small catch-up batches rather than losing effective throughput.
        return (std::max)(maximum_batch_bytes_locked() * 2.0,
                          bytes_per_second_locked() * 0.05);
    }

    [[nodiscard]] std::size_t queue_limit_bytes_locked() const {
        const auto one_hundred_ms = static_cast<std::size_t>(
            bytes_per_second_locked() * 0.1);
        return (std::clamp)(one_hundred_ms,
                            std::size_t{64 * 1024}, std::size_t{2 * 1024 * 1024});
    }

    void run() {
        std::unique_lock lock(mutex_);
        auto deadline = std::chrono::steady_clock::now() + interval_;
        while (!stopping_) {
            if (queue_.empty() || !send_) {
                changed_.wait(lock, [&] { return stopping_ || (!queue_.empty() && send_); });
                if (stopping_) break;
                // Do not impose a full pacer tick before every new frame. Give
                // the frame one bounded interval of credit, send that small
                // first batch immediately, then resume normal leaky-bucket
                // pacing for the rest of the access unit.
                const auto now = std::chrono::steady_clock::now();
                deadline = now;
                last_budget_update_ = now;
                budget_bytes_ = (std::max)(budget_bytes_, maximum_batch_bytes_locked());
            }

            changed_.wait_until(lock, deadline, [&] { return stopping_; });
            if (stopping_) break;
            const auto now = std::chrono::steady_clock::now();
            const double lateness = (std::max)(0.0,
                std::chrono::duration<double, std::milli>(now - deadline).count());
            scheduler_lateness_ms_ = scheduler_lateness_ms_ == 0.0
                ? lateness : scheduler_lateness_ms_ * 0.9 + lateness * 0.1;

            const double elapsed = std::chrono::duration<double>(
                now - last_budget_update_).count();
            last_budget_update_ = now;
            budget_bytes_ = (std::min)(
                budget_bytes_ + elapsed * bytes_per_second_locked(),
                maximum_budget_bytes_locked());

            rtc::message_vector batch;
            std::size_t batch_bytes = 0;
            constexpr std::size_t maximum_packets = 32;
            while (!queue_.empty() && batch.size() < maximum_packets &&
                   budget_bytes_ > 0.0) {
                const std::size_t size = queue_.front().message->size();
                if (!batch.empty() &&
                    static_cast<double>(batch_bytes + size) > maximum_batch_bytes_locked()) break;
                batch_bytes += size;
                queued_bytes_ -= size;
                batch.push_back(std::move(queue_.front().message));
                queue_.pop();
                budget_bytes_ -= static_cast<double>(size);
            }
            const auto send = send_;
            const bool catch_up = !queue_.empty() && budget_bytes_ > 0.0;
            const auto next_delay = catch_up ? std::chrono::milliseconds(1) : interval_;
            deadline = now + next_delay;

            lock.unlock();
            std::size_t parity_bytes = 0;
            for (auto& message : batch) {
                try {
                    if (repair_) parity_bytes += repair_->protect(*message);
                    send(std::move(message));
                } catch (...) {
                    // Closing a PeerConnection must not terminate the pacer thread.
                }
            }
            lock.lock();
            budget_bytes_ -= static_cast<double>(parity_bytes);
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::queue<QueuedPacket> queue_;
    rtc::message_callback send_;
    std::shared_ptr<RepairLink> repair_;
    std::function<void()> overflow_callback_;
    std::uint64_t bitrate_bps_ = 0;
    std::chrono::milliseconds interval_{2};
    std::size_t queued_bytes_ = 0;
    double budget_bytes_ = 0.0;
    double scheduler_lateness_ms_ = 0.0;
    std::uint64_t dropped_batches_ = 0;
    std::uint64_t dropped_packets_ = 0;
    std::chrono::steady_clock::time_point last_budget_update_;
    bool stopping_ = false;
    bool timer_resolution_acquired_ = false;
    std::thread worker_;
};

} // namespace

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
std::shared_ptr<rtc::MediaHandler> make_av1_rtp_receiver(
    std::function<void()> request_keyframe, std::function<void(std::string)> diagnostic) {
    return std::make_shared<Av1RtpDepacketizer>(std::move(request_keyframe), std::move(diagnostic));
}
#endif

struct WebRtcTransport::Impl : std::enable_shared_from_this<WebRtcTransport::Impl> {
    Configuration configuration;
    Callbacks callbacks;
    std::shared_ptr<rtc::PeerConnection> peer_connection;
    std::shared_ptr<rtc::DataChannel> data_channel;
    std::shared_ptr<rtc::DataChannel> video_data_channel;
    const std::shared_ptr<RepairLink> repair = std::make_shared<RepairLink>();
    std::atomic_bool repair_agreed{false};
    std::atomic_bool offered_stream_status_v12{false};
    std::atomic_bool stream_status_v12_agreed{false};
    std::atomic_uint pending_extensions{0};
    std::atomic_uint agreed_extensions{0};
    std::shared_ptr<rtc::Track> video_track;
    std::shared_ptr<rtc::Track> audio_track;
    std::atomic_bool audio_open{false};
    std::atomic_uint32_t audio_bitrate{0};
    std::shared_ptr<rtc::MediaHandler> video_sender_handler;
    std::shared_ptr<AdaptivePacingHandler> video_pacer;
    mutable std::mutex channel_mutex;
    std::mutex video_pacing_mutex;
    bool video_pacing_configured = false;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    std::mutex video_timestamp_mutex;
    std::shared_ptr<weak::Receiver> protected_receiver;
    std::uint32_t last_video_timestamp = 0;
    std::uint64_t video_timestamp_wraps = 0;
    bool have_video_timestamp = false;
#endif
    std::atomic<State> connection_state{State::New};
    std::atomic<IceState> current_ice_state{IceState::New};
    std::atomic<GatheringState> current_gathering_state{GatheringState::New};
    std::atomic_bool started{false};
    std::atomic_bool open{false};
    std::atomic_bool video_open{false};
    std::atomic<VideoCodec> negotiated_codec{configuration.video_codec};
    std::atomic_int negotiated_payload{-1};
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    std::shared_ptr<rtc::Track> pending_video_receiver;
#endif
    std::atomic_bool video_data_open{false};
    std::atomic_bool closing{false};
    std::atomic_bool closed_notified{false};

    Impl(Configuration config, Callbacks callback_set)
        : configuration(std::move(config)), callbacks(std::move(callback_set)) {}

    void initialize() {
        if (!valid_opus_bitrate(configuration.audio_bitrate_bps))
            throw std::invalid_argument("Opus bitrate must be 6000..510000 bps");
        if (configuration.data_channel_label.empty()) {
            throw std::invalid_argument("WebRTC data channel label must not be empty");
        }
        if (configuration.enable_video_data_channel &&
            (configuration.video_data_channel_label.empty() ||
             configuration.video_data_channel_label == configuration.data_channel_label)) {
            throw std::invalid_argument("WebRTC video data channel label is invalid");
        }
        if ((configuration.audio_direction == VideoDirection::SendOnly && configuration.role != Role::Answerer) ||
            (configuration.audio_direction == VideoDirection::ReceiveOnly && configuration.role != Role::Offerer))
            throw std::invalid_argument("Opus audio must flow from answerer to offerer");
        if (configuration.video_direction == VideoDirection::SendOnly &&
            configuration.role != Role::Answerer) {
            throw std::invalid_argument("WebRTC sending video track must use the answerer role");
        }
        if (configuration.video_direction == VideoDirection::ReceiveOnly &&
            configuration.role != Role::Offerer) {
            throw std::invalid_argument("WebRTC receiving video track must use the offerer role");
        }
#if !REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        if (configuration.video_direction == VideoDirection::ReceiveOnly) {
            throw std::invalid_argument(
                "Native WebRTC video receive support is not enabled in this build");
        }
#endif
        if (configuration.port_range_begin > configuration.port_range_end) {
            throw std::invalid_argument("WebRTC ICE port range is invalid");
        }

        static std::once_flag logger_once;
        std::call_once(logger_once, [] { rtc::InitLogger(rtc::LogLevel::Warning); });

        rtc::Configuration rtc_config;
        for (const auto& url : configuration.ice_servers) {
            rtc::IceServer server(url);
            if (server.type != rtc::IceServer::Type::Stun || !url.starts_with("stun:")) {
                throw std::invalid_argument("WebRTC transport accepts STUN servers only");
            }
            rtc_config.iceServers.push_back(std::move(server));
        }
        rtc_config.bindAddress = configuration.bind_address;
        rtc_config.portRangeBegin = configuration.port_range_begin;
        rtc_config.portRangeEnd = configuration.port_range_end;
        rtc_config.enableIceTcp = configuration.enable_ice_tcp;

        peer_connection = std::make_shared<rtc::PeerConnection>(std::move(rtc_config));
        const std::weak_ptr<Impl> weak_self = weak_from_this();

        peer_connection->onLocalDescription([weak_self](rtc::Description description) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (self->offers_repair() || self->repair_agreed.load())
                    description.addAttribute(weak::capability);
                const auto type = description.typeString();
                if (type == "offer" && self->configuration.role == Role::Offerer &&
                    self->configuration.video_direction == VideoDirection::ReceiveOnly) {
                    description.addAttribute(protocol::kStreamStatusV12Attribute);
                    self->offered_stream_status_v12 = true;
                } else if (type == "answer" && self->configuration.role == Role::Answerer &&
                           self->configuration.video_direction == VideoDirection::SendOnly) {
                    const bool supported = self->offered_stream_status_v12.load();
                    if (supported) description.addAttribute(protocol::kStreamStatusV12Attribute);
                    self->stream_status_v12_agreed = supported;
                    const auto accepted = self->pending_extensions.load();
                    for (const auto& [flag, attribute] : kControlExtensions) {
                        if (accepted & static_cast<unsigned>(flag))
                            description.addAttribute(std::string(attribute));
                    }
                    self->agreed_extensions = accepted;
                }
                invoke_callback(self->callbacks.on_local_description,
                    LocalDescription{std::string(description), type});
            }
        });
        peer_connection->onLocalCandidate([weak_self](rtc::Candidate candidate) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                invoke_callback(self->callbacks.on_local_candidate, to_public_candidate(candidate));
            }
        });
        peer_connection->onStateChange([weak_self](rtc::PeerConnection::State state) {
            if (const auto self = weak_self.lock()) {
                const State public_state = to_public_state(state);
                self->connection_state.store(public_state);
                invoke_callback(self->callbacks.on_state_changed, public_state);
            }
        });
        peer_connection->onIceStateChange([weak_self](rtc::PeerConnection::IceState state) {
            if (const auto self = weak_self.lock()) {
                const IceState public_state = to_public_ice_state(state);
                self->current_ice_state.store(public_state);
                invoke_callback(self->callbacks.on_ice_state_changed, public_state);
            }
        });
        peer_connection->onGatheringStateChange(
            [weak_self](rtc::PeerConnection::GatheringState state) {
                if (const auto self = weak_self.lock()) {
                    const GatheringState public_state = to_public_gathering_state(state);
                    self->current_gathering_state.store(public_state);
                    invoke_callback(self->callbacks.on_gathering_state_changed, public_state);
                }
            });
        peer_connection->onDataChannel([weak_self](std::shared_ptr<rtc::DataChannel> channel) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (self->configuration.role != Role::Answerer) {
                    channel->close();
                    self->report_error("Unexpected remote-created WebRTC data channel");
                    return;
                }
                if (channel->label() == weak::label && self->repair_agreed.load()) {
                    self->attach_repair(std::move(channel));
                    return;
                }
                if (channel->label() == self->configuration.data_channel_label) {
                    self->attach_data_channel(std::move(channel), false);
                    return;
                }
                if (self->configuration.enable_video_data_channel &&
                    channel->label() == self->configuration.video_data_channel_label) {
                    self->attach_data_channel(std::move(channel), true);
                    return;
                }
                {
                    const std::string label = channel->label();
                    channel->close();
                    self->report_error("Unexpected WebRTC data channel label: " + label);
                }
            }
        });
        peer_connection->onTrack([weak_self](std::shared_ptr<rtc::Track> track) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (track->description().type() == "audio") {
                    self->answer_audio_track(std::move(track));
                    return;
                }
                if (self->configuration.video_direction != VideoDirection::SendOnly ||
                    track->description().type() != "video") {
                    track->close();
                    self->report_error("Unexpected remote-created WebRTC media track");
                    return;
                }
                self->attach_video_track(std::move(track), true);
            }
        });
    }

    bool offers_repair() const {
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        const auto& codecs = configuration.video_codecs;
        const bool can_receive_av1 = !codecs ? configuration.video_codec == VideoCodec::AV1 :
            std::find(codecs->begin(), codecs->end(), VideoCodec::AV1) != codecs->end();
        return callbacks.on_video_frame && configuration.video_direction == VideoDirection::ReceiveOnly &&
               can_receive_av1 && !configuration.enable_video_data_channel;
#else
        return false;
#endif
    }

    void attach_repair(std::shared_ptr<rtc::DataChannel> channel) {
        std::shared_ptr<rtc::DataChannel> empty;
        if (!repair->channel.compare_exchange_strong(empty, channel)) {
            channel->close();
            return;
        }
        const auto weak_self = weak_from_this();
        channel->onMessage([weak_self](rtc::binary data) {
            const auto self = weak_self.lock();
            if (!self || self->closing.load()) return;
            if (self->configuration.video_direction == VideoDirection::SendOnly) {
                if (data.size() != sizeof(weak::DelayReport)) return;
                weak::DelayReport report;
                std::memcpy(&report, data.data(), sizeof(report));
                if (report.magic != weak::DelayReport{}.magic || report.overuse > 1 ||
                    !report.delivered_bps || report.delivered_bps > 1'000'000'000u) return;
                VideoFeedback feedback;
                feedback.delivered_bps = report.delivered_bps;
                feedback.delay_overuse = report.overuse != 0;
                self->repair->observe(feedback);
                invoke_callback(self->callbacks.on_video_feedback, feedback);
            }
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            else if (self->protected_receiver) {
                ++self->repair->received;
                self->protected_receiver->parity(std::move(data));
            }
#endif
        }, [](std::string) {});
    }

    void start() {
        if (closing.load()) throw std::logic_error("WebRTC transport is closed");
        if (started.exchange(true)) throw std::logic_error("WebRTC transport is already started");
        if (configuration.role == Role::Offerer) {
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            if (configuration.video_direction == VideoDirection::ReceiveOnly) {
                rtc::Description::Video media(
                    "video", rtc::Description::Direction::RecvOnly);
                const auto add_codec = [&](VideoCodec codec, int pt) {
                    switch (codec) {
                    case VideoCodec::H264: media.addH264Codec(pt); break;
                    case VideoCodec::H265: media.addH265Codec(pt, "profile-id=1"); break;
                    case VideoCodec::AV1: media.addAV1Codec(pt); break;
                    }
                };
                if (!configuration.video_codecs) {
                    add_codec(configuration.video_codec, 96);
                    attach_video_track(peer_connection->addTrack(std::move(media)), false);
                } else {
                    if (configuration.enable_video_data_channel || configuration.video_codecs->empty() ||
                        configuration.video_codecs->size() > 3)
                        throw std::invalid_argument("Invalid native video codec offer configuration");
                    media.addAttribute(kNativeVideoCodecsAttribute);
                    // Keep the historical AV1 payload type for compatibility. Order, not PT, sets preference.
                    for (const auto codec : *configuration.video_codecs)
                        add_codec(codec, codec == VideoCodec::AV1 ? 96 : codec == VideoCodec::H265 ? 98 : 97);
                    pending_video_receiver = peer_connection->addTrack(std::move(media));
                }
            }
#endif
            if (configuration.audio_direction == VideoDirection::ReceiveOnly) {
                rtc::Description::Audio media("audio", rtc::Description::Direction::RecvOnly);
                media.addOpusCodec(111, opus_fmtp(configuration.audio_bitrate_bps));
                attach_audio_track(peer_connection->addTrack(std::move(media)), false);
            }
            attach_data_channel(peer_connection->createDataChannel(configuration.data_channel_label), false);
            if (configuration.enable_video_data_channel) {
                rtc::DataChannelInit init;
                init.reliability.unordered = true;
                init.reliability.maxRetransmits = 0;
                attach_data_channel(peer_connection->createDataChannel(
                    configuration.video_data_channel_label, std::move(init)), true);
            }
        }
    }

    void attach_data_channel(std::shared_ptr<rtc::DataChannel> channel, bool video_data) {
        bool already_attached = false;
        {
            std::lock_guard lock(channel_mutex);
            auto& target = video_data ? video_data_channel : data_channel;
            if (target && !target->isClosed()) {
                already_attached = true;
            } else {
                target = channel;
            }
        }
        if (already_attached) {
            channel->close();
            report_error("WebRTC transport already has a data channel");
            return;
        }

        const std::weak_ptr<Impl> weak_self = weak_from_this();
        channel->onOpen([weak_self, video_data] {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (video_data) {
                    self->video_data_open.store(true);
                    invoke_callback(self->callbacks.on_video_data_open);
                } else {
                    self->open.store(true);
                    invoke_callback(self->callbacks.on_open);
                }
            }
        });
        channel->onClosed([weak_self, video_data] {
            if (const auto self = weak_self.lock()) {
                if (video_data) self->video_data_open.store(false);
                else self->open.store(false);
                self->notify_closed();
            }
        });
        channel->onError([weak_self](std::string error) {
            if (const auto self = weak_self.lock()) self->report_error(std::move(error));
        });
        channel->onMessage(
            [weak_self, video_data](rtc::binary data) {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    std::vector<std::uint8_t> message(data.size());
                    if (!data.empty()) std::memcpy(message.data(), data.data(), data.size());
                    if (video_data) {
                        invoke_callback(self->callbacks.on_video_binary, std::move(message));
                    } else {
                        invoke_callback(self->callbacks.on_binary, std::move(message));
                    }
                }
            },
            [weak_self, video_data](std::string data) {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    if (video_data) self->report_error("Video DataChannel received text");
                    else invoke_callback(self->callbacks.on_text, std::move(data));
                }
            });

        if (channel->isOpen() && !closing.load()) {
            if (video_data) {
                video_data_open.store(true);
                invoke_callback(callbacks.on_video_data_open);
            } else {
                open.store(true);
                invoke_callback(callbacks.on_open);
            }
        }
    }

    static void reject_audio(const std::shared_ptr<rtc::Track>& track) noexcept {
        try {
            // Preserve the offered MID while explicitly rejecting this optional m-line.
            auto description = track->description();
            description.setDirection(rtc::Description::Direction::Inactive);
            description.markRemoved();
            track->setDescription(std::move(description));
        } catch (...) {}
        try { track->close(); } catch (...) {}
    }

    void answer_audio_track(std::shared_ptr<rtc::Track> track) noexcept {
        try {
            const auto description = track->description();
            // onTrack exposes the reciprocal direction; only recvonly offers opt in.
            if (configuration.audio_direction == VideoDirection::SendOnly &&
                !description.isRemoved() && description.direction() == rtc::Description::Direction::SendOnly) {
                attach_audio_track(track, true);
                return;
            }
        } catch (...) {}
        reject_audio(track);
    }

    void attach_audio_track(std::shared_ptr<rtc::Track> track, bool sending) {
        auto description = track->description();
        std::optional<int> payload;
        for (int candidate : description.payloadTypes()) {
            const auto* map = description.rtpMap(candidate);
            if (map && opus_parameter_name(map->format, "opus") &&
                map->clockRate == 48000 && map->encParams == "2") {
                payload = candidate; break;
            }
        }
        // Audio is optional. Unsupported/duplicate tracks must not kill video.
        const auto bitrate = payload ? opus_bitrate_from_fmtp(description.rtpMap(*payload)->fmtps) : std::nullopt;
        if (!bitrate) { reject_audio(track); return; }
        if (const auto current = current_audio_track(); current && !current->isClosed()) {
            reject_audio(track);
            return;
        }
        const std::weak_ptr<Impl> weak_self = weak_from_this();
        if (sending) {
            for (int candidate : description.payloadTypes())
                if (candidate != *payload) description.removeRtpMap(candidate);
            auto* opus = description.rtpMap(*payload);
            opus->fmtps = {opus_fmtp(*bitrate)};
            description.setDirection(rtc::Description::Direction::SendOnly);
            const auto ssrc = random_ssrc();
            description.clearSSRCs();
            description.addSSRC(ssrc, "remoe-audio", "remoe-stream", "remoe-audio");
            track->setDescription(std::move(description));
            auto config = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, "remoe-audio", *payload, 48000);
            config->startTimestamp = 0;
            config->timestamp = 0;
            auto packetizer = std::make_shared<rtc::OpusRtpPacketizer>(config);
            packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(config));
            track->setMediaHandler(std::move(packetizer));
        } else {
            auto depacketizer = std::make_shared<rtc::OpusRtpDepacketizer>();
            depacketizer->addToChain(std::make_shared<rtc::RtcpReceivingSession>());
            track->setMediaHandler(std::move(depacketizer));
            track->onFrame([weak_self](rtc::binary data, rtc::FrameInfo info) {
                if (const auto self = weak_self.lock(); self && !self->closing.load() &&
                    self->audio_bitrate != 0 && !data.empty() && data.size() <= 1275) {
                    std::vector<std::uint8_t> packet(data.size());
                    std::memcpy(packet.data(), data.data(), data.size());
                    invoke_callback(self->callbacks.on_audio_frame, std::move(packet), info.timestamp);
                }
            });
        }
        {
            std::lock_guard lock(channel_mutex);
            audio_track = track;
            if (sending) audio_bitrate = *bitrate;
        }
        track->onOpen([weak_self] {
            if (const auto self = weak_self.lock(); self && !self->closing.load() && self->audio_bitrate != 0) {
                self->audio_open = true;
                invoke_callback(self->callbacks.on_audio_open);
            }
        });
        track->onClosed([weak_self] { if (const auto self = weak_self.lock()) self->audio_open = false; });
        track->onError([weak_self](std::string) { if (const auto self = weak_self.lock()) self->audio_open = false; });
        if (track->isOpen() && !closing.load() && audio_bitrate != 0) audio_open = true;
    }

    void attach_video_track(std::shared_ptr<rtc::Track> track, bool sending) {
        auto description = track->description();
        const auto codec = negotiated_codec.load();
        const auto selected_pt = negotiated_payload.load();
        const auto payload_type = selected_pt == -1 ? find_payload_type(description, codec) :
            std::optional{static_cast<std::uint8_t>(selected_pt)};
        if (!payload_type || !description.rtpMap(*payload_type) ||
            (selected_pt != -1 && !compatible_native_payload(*description.rtpMap(*payload_type), codec))) {
            track->close();
            report_error("Peer did not offer the configured " +
                         std::string(video_codec_name(codec)) + " video codec");
            return;
        }

        bool already_attached = false;
        {
            std::lock_guard lock(channel_mutex);
            if (video_track && !video_track->isClosed()) already_attached = true;
            else video_track = track;
        }
        if (already_attached) {
            track->close();
            report_error("WebRTC transport already has a video track");
            return;
        }

        if (sending) {
            for (const int candidate : description.payloadTypes()) {
                if (candidate != *payload_type) description.removeRtpMap(candidate);
            }
            const std::uint32_t ssrc = random_ssrc();
            description.clearSSRCs();
            description.addSSRC(ssrc, "remoe-video", "remoe-stream", "remoe-video");
            track->setDescription(std::move(description));

            auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(
                ssrc, "remoe-video", *payload_type, rtc::RtpPacketizer::VideoClockRate);
            // Preserve the sender's monotonic timestamp epoch in RTP rather than
            // adding libdatachannel's random offset. The receiver unwraps the
            // 32-bit RTP clock across long sessions.
            rtp->startTimestamp = 0;
            rtp->timestamp = 0;
            std::shared_ptr<rtc::MediaHandler> packetizer;
            if (codec == VideoCodec::H264) {
                packetizer = std::make_shared<rtc::H264RtpPacketizer>(
                    rtc::NalUnit::Separator::StartSequence, rtp);
            } else if (codec == VideoCodec::H265) {
                packetizer = std::make_shared<rtc::H265RtpPacketizer>(
                    rtc::NalUnit::Separator::StartSequence, rtp);
            } else {
                packetizer = std::make_shared<rtc::AV1RtpPacketizer>(
                    rtc::AV1RtpPacketizer::Packetization::TemporalUnit, rtp);
            }
            packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp));
            // Fixed-quality screen changes can produce multi-megabyte AV1
            // frames. Keep enough RTP history for the receiver's delayed NACKs
            // instead of evicting the beginning of the burst after 512 packets.
            packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>(8192));
            const std::weak_ptr<Impl> weak_self = weak_from_this();
            packetizer->addToChain(std::make_shared<rtc::PliHandler>([weak_self] {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    // Protect the next recovery key frame, unless the receiver
                    // is already reporting congestion.
                    if (self->repair_agreed) self->repair->protect_until = RepairLink::now_ms() + 2000;
                    invoke_callback(self->callbacks.on_video_keyframe_requested);
                }
            }));
            packetizer->addToChain(std::make_shared<RtcpFeedbackObserver>(
                [weak_self](WebRtcTransport::VideoFeedback feedback) {
                    if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                        if (self->repair_agreed) self->repair->observe(feedback);
                        invoke_callback(self->callbacks.on_video_feedback, feedback);
                    }
                }));
            video_sender_handler = packetizer;
            track->setMediaHandler(std::move(packetizer));
        } else {
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            auto receiver = std::make_shared<rtc::RtcpReceivingSession>();
            std::shared_ptr<rtc::MediaHandler> depacketizer;
            const std::weak_ptr<Impl> weak_self = weak_from_this();
            if (codec == VideoCodec::H264) {
                depacketizer = std::make_shared<rtc::H264RtpDepacketizer>(
                    rtc::NalUnit::Separator::StartSequence);
            } else if (codec == VideoCodec::H265) {
                depacketizer = std::make_shared<rtc::H265RtpDepacketizer>(
                    rtc::NalUnit::Separator::StartSequence);
            } else {
                depacketizer = make_av1_rtp_receiver(
                    [weak_self] {
                        if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                            if (const auto video = self->current_video_track();
                                video && video->isOpen()) {
                                (void)video->requestKeyframe();
                            }
                        }
                    },
                    [weak_self](std::string message) {
                        if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                            invoke_callback(self->callbacks.on_diagnostic, std::move(message));
                        }
                    });
            }
            auto deliver = [weak_self, codec](rtc::binary data, rtc::FrameInfo info) {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    std::vector<std::uint8_t> frame(data.size());
                    if (!data.empty()) std::memcpy(frame.data(), data.data(), data.size());
                    std::uint64_t extended_timestamp = info.timestamp;
                    {
                        std::lock_guard lock(self->video_timestamp_mutex);
                        if (self->have_video_timestamp && info.timestamp < self->last_video_timestamp &&
                            self->last_video_timestamp - info.timestamp > 0x80000000u) {
                            self->video_timestamp_wraps += (std::uint64_t{1} << 32);
                        }
                        self->last_video_timestamp = info.timestamp;
                        self->have_video_timestamp = true;
                        extended_timestamp += self->video_timestamp_wraps;
                    }
                    const std::uint64_t timestamp_us = extended_timestamp * 1'000'000u /
                        rtc::RtpPacketizer::VideoClockRate;
                    const bool key_frame = encoded_key_frame(codec, frame);
                    invoke_callback(self->callbacks.on_video_frame,
                                    std::move(frame), timestamp_us, key_frame);
                }
            };
            if (codec == VideoCodec::AV1 && offers_repair()) {
                protected_receiver = std::make_shared<weak::Receiver>(
                    depacketizer, deliver, [feedback = repair](const weak::DelayReport& report) {
                        try {
                            const auto link = feedback->channel.load();
                            if (!link || !link->isOpen() || link->bufferedAmount() > 4096) return;
                            (void)link->send(reinterpret_cast<const rtc::byte*>(&report), sizeof(report));
                        } catch (...) {} // Optional feedback can be lost during close.
                    });
                depacketizer = protected_receiver;
            } else {
                track->onFrame(std::move(deliver));
            }
            // Incoming chains run backwards. RTCP counts original packets only.
            depacketizer->addToChain(std::move(receiver));
            track->setMediaHandler(std::move(depacketizer));
#else
            track->close();
            report_error("Native WebRTC video receive support is not enabled in this build");
            return;
#endif
        }

        const std::weak_ptr<Impl> weak_self = weak_from_this();
        track->onOpen([weak_self] {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                self->video_open.store(true);
                invoke_callback(self->callbacks.on_video_open);
            }
        });
        track->onClosed([weak_self] {
            if (const auto self = weak_self.lock()) self->video_open.store(false);
        });
        track->onError([weak_self](std::string error) {
            if (const auto self = weak_self.lock()) self->report_error(std::move(error));
        });
        if (track->isOpen() && !closing.load()) {
            video_open.store(true);
            invoke_callback(callbacks.on_video_open);
        }
    }

    std::shared_ptr<rtc::DataChannel> current_channel() const {
        std::lock_guard lock(channel_mutex);
        return data_channel;
    }

    std::shared_ptr<rtc::Track> current_audio_track() const {
        std::lock_guard lock(channel_mutex);
        return audio_track;
    }

    std::shared_ptr<rtc::Track> current_video_track() const {
        std::lock_guard lock(channel_mutex);
        return video_track;
    }

    std::shared_ptr<rtc::DataChannel> current_video_data_channel() const {
        std::lock_guard lock(channel_mutex);
        return video_data_channel;
    }

    void report_error(std::string error) const noexcept {
        invoke_callback(callbacks.on_error, std::move(error));
    }

    void notify_closed() noexcept {
        if (!closed_notified.exchange(true)) invoke_callback(callbacks.on_closed);
    }

    void close() noexcept {
        if (closing.exchange(true)) return;
        open.store(false);
        video_open.store(false);
        audio_open.store(false);
        video_data_open.store(false);

        // Stop and join the pacing worker before its Track callbacks disappear.
        std::shared_ptr<AdaptivePacingHandler> pacer;
        {
            std::lock_guard lock(video_pacing_mutex);
            pacer = std::move(video_pacer);
            video_pacing_configured = false;
        }
        pacer.reset();

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        // No receiver or channel locks held. Late RTP can no longer enqueue
        // work once the channel starts tearing down.
        if (protected_receiver) protected_receiver->stop_feedback();
#endif
        try {
            if (const auto channel = repair->channel.exchange({})) {
                channel->resetCallbacks();
                channel->close();
            }
            if (const auto channel = current_channel()) {
                channel->resetCallbacks();
                channel->close();
            }
            if (const auto channel = current_video_data_channel()) {
                channel->resetCallbacks();
                channel->close();
            }
            if (const auto track = current_audio_track()) {
                track->resetCallbacks();
                track->close();
            }
            if (const auto track = current_video_track()) {
                track->resetCallbacks();
                track->close();
            }
            if (peer_connection) {
                peer_connection->resetCallbacks();
                peer_connection->close();
            }
        } catch (...) {
        }

        connection_state.store(State::Closed);
        current_ice_state.store(IceState::Closed);
        notify_closed();
    }
};

WebRtcTransport::WebRtcTransport(Configuration configuration, Callbacks callbacks)
    : impl_(std::make_shared<Impl>(std::move(configuration), std::move(callbacks))) {
    impl_->initialize();
}

WebRtcTransport::~WebRtcTransport() {
    close();
}

void WebRtcTransport::start() {
    impl_->start();
}

void WebRtcTransport::set_remote_description(std::string_view sdp, std::string_view type) {
    if (sdp.empty()) throw std::invalid_argument("Remote WebRTC SDP must not be empty");
    if (type.empty()) throw std::invalid_argument("Remote WebRTC SDP type must not be empty");
    if (impl_->closing.load()) throw std::logic_error("WebRTC transport is closed");
    rtc::Description remote{std::string(sdp), std::string(type)};
    const auto& config = impl_->configuration;
    if (config.video_codecs &&
        ((type == "offer" && config.video_direction == VideoDirection::SendOnly) ||
         (type == "answer" && config.video_direction == VideoDirection::ReceiveOnly))) {
        const bool answer = type == "answer";
        for (int i = 0; i < remote.mediaCount(); ++i) {
            const auto entry = std::as_const(remote).media(i);
            const auto* media = std::get_if<const rtc::Description::Media*>(&entry);
            if (!media || (*media)->type() != "video" || (*media)->isRemoved()) continue;
            const auto attrs = (*media)->attributes();
            if (!answer && std::find(attrs.begin(), attrs.end(), kNativeVideoCodecsAttribute) == attrs.end())
                break; // Browser and older native offers retain the fixed codec.
            const auto direction = (*media)->direction();
            if (direction != rtc::Description::Direction::SendRecv &&
                direction != (answer ? rtc::Description::Direction::SendOnly :
                                     rtc::Description::Direction::RecvOnly)) continue;
            const auto selected = pick_native_video(**media, *config.video_codecs);
            if (!selected) throw std::invalid_argument("No compatible native RTP video codec");
            if (const int previous = impl_->negotiated_payload; previous != -1 &&
                (previous != selected->payload_type || impl_->negotiated_codec.load() != selected->codec))
                throw std::invalid_argument("Cannot change the negotiated codec of an active RTP track");
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            if (answer && impl_->pending_video_receiver) {
                const auto offered = impl_->pending_video_receiver->description();
                const auto* map = offered.rtpMap(selected->payload_type);
                if ((*media)->mid() != offered.mid() || !map || !compatible_native_payload(*map, selected->codec))
                    throw std::invalid_argument("Peer answered with an unoffered RTP video payload");
            }
#endif
            impl_->negotiated_codec = selected->codec;
            impl_->negotiated_payload = selected->payload_type;
            break;
        }
        if (answer && impl_->negotiated_payload.load() == -1)
            throw std::invalid_argument("Peer did not answer with a native RTP video track");
    }
    const auto attributes = remote.attributes();
    const bool peer_supports_repair =
        std::find(attributes.begin(), attributes.end(), weak::capability) != attributes.end();
    const bool peer_supports_stream_status_v12 =
        std::find(attributes.begin(), attributes.end(), protocol::kStreamStatusV12Attribute) != attributes.end();
    impl_->repair_agreed = peer_supports_repair && impl_->negotiated_codec.load() == VideoCodec::AV1 &&
        (impl_->offers_repair() || config.video_direction == VideoDirection::SendOnly);
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    if (type == "answer" && impl_->pending_video_receiver)
        impl_->attach_video_track(std::move(impl_->pending_video_receiver), false);
#endif
    if (impl_->configuration.audio_direction == VideoDirection::ReceiveOnly && type == "answer") {
        impl_->audio_bitrate = 0;
        const auto track = impl_->current_audio_track();
        if (track) {
            const auto offered = track->description();
            for (int i = 0; i < remote.mediaCount(); ++i) {
                const auto entry = std::as_const(remote).media(i);
                const auto* media = std::get_if<const rtc::Description::Media*>(&entry);
                if (!media || (*media)->mid() != offered.mid() || (*media)->type() != "audio" ||
                    (*media)->isRemoved() || (*media)->direction() != rtc::Description::Direction::SendOnly) continue;
                for (int pt : (*media)->payloadTypes()) {
                    const auto* map = (*media)->rtpMap(pt);
                    if (!offered.rtpMap(pt) || !map || !opus_parameter_name(map->format, "opus") ||
                        map->clockRate != 48000 || map->encParams != "2") continue;
                    const auto bitrate = opus_bitrate_from_fmtp(map->fmtps);
                    if (bitrate && *bitrate <= impl_->configuration.audio_bitrate_bps) impl_->audio_bitrate = *bitrate;
                    break;
                }
                break;
            }
        }
    }
    const bool accepting_offer = type == "offer" && impl_->configuration.role == Role::Answerer;
    if (accepting_offer) {
        impl_->offered_stream_status_v12 = peer_supports_stream_status_v12;
        impl_->agreed_extensions = 0;
        impl_->pending_extensions = accepted_control_extensions(attributes, impl_->callbacks.control_extensions);
    }
    try {
        impl_->peer_connection->setRemoteDescription(std::move(remote));
    } catch (...) {
        if (accepting_offer) {
            impl_->offered_stream_status_v12 = false;
            impl_->stream_status_v12_agreed = false;
            impl_->pending_extensions = 0;
            impl_->agreed_extensions = 0;
        }
        throw;
    }
    if (type == "answer" && impl_->configuration.role == Role::Offerer) {
        impl_->stream_status_v12_agreed =
            impl_->offered_stream_status_v12.load() && peer_supports_stream_status_v12;
    }
    if (type == "answer" && impl_->offers_repair() && impl_->repair_agreed) {
        rtc::DataChannelInit init;
        init.reliability.unordered = true;
        init.reliability.maxRetransmits = 0;
        impl_->attach_repair(impl_->peer_connection->createDataChannel(weak::label, std::move(init)));
    }
}

bool WebRtcTransport::supports_extension(SessionExtension extension) const noexcept {
    return !impl_->closing.load() && (impl_->agreed_extensions.load() & static_cast<unsigned>(extension)) != 0;
}

bool WebRtcTransport::has_stream_status_v12() const noexcept {
    return impl_->stream_status_v12_agreed.load();
}

WebRtcTransport::VideoCodec WebRtcTransport::negotiated_video_codec() const noexcept {
    return impl_->negotiated_codec.load();
}

void WebRtcTransport::add_remote_candidate(std::string_view candidate, std::string_view mid) {
    if (candidate.empty()) throw std::invalid_argument("Remote WebRTC ICE candidate must not be empty");
    if (impl_->closing.load()) throw std::logic_error("WebRTC transport is closed");
    impl_->peer_connection->addRemoteCandidate(
        rtc::Candidate(std::string(candidate), std::string(mid)));
}

bool WebRtcTransport::send_text(std::string_view message) noexcept {
    try {
        const auto channel = impl_->current_channel();
        if (!channel || !channel->isOpen()) return false;
        (void)channel->send(std::string(message));
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::send_binary(std::span<const std::uint8_t> message) noexcept {
    try {
        const auto channel = impl_->current_channel();
        if (!channel || !channel->isOpen()) return false;
        (void)channel->send(
            reinterpret_cast<const rtc::byte*>(message.data()), message.size());
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::send_stream_status(std::uint32_t media_bitrate_bps,
                                         std::uint64_t pacing_bitrate_bps,
                                         std::uint32_t encode_time_us) noexcept {
    protocol::StreamStatusV12 status;
    if (!has_stream_status_v12()) status.base = protocol::StreamStatus{};
    status.base.media_bitrate_bps = media_bitrate_bps;
    status.base.pacing_bitrate_bps = pacing_bitrate_bps;
    status.encode_time_us = encode_time_us;
    return send_binary(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(&status), status.base.header_size));
}

bool WebRtcTransport::send_video_binary(std::span<const std::uint8_t> message) noexcept {
    try {
        const auto channel = impl_->current_video_data_channel();
        if (!channel || !channel->isOpen()) return false;
        (void)channel->send(
            reinterpret_cast<const rtc::byte*>(message.data()), message.size());
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

std::uint32_t WebRtcTransport::audio_bitrate_bps() const noexcept {
    return impl_ ? impl_->audio_bitrate.load() : 0;
}

bool WebRtcTransport::has_video_repair() const noexcept {
    const auto channel = impl_->repair->channel.load();
    return channel && channel->isOpen();
}

bool WebRtcTransport::is_audio_open() const noexcept {
    return impl_ && impl_->audio_open.load() && impl_->audio_bitrate.load() != 0;
}

bool WebRtcTransport::send_audio_frame(std::span<const std::uint8_t> packet,
                                      std::uint64_t timestamp_us) noexcept {
    if (packet.empty() || packet.size() > 1275 ||
        impl_->configuration.audio_direction != VideoDirection::SendOnly) return false;
    try {
        const auto track = impl_->current_audio_track();
        if (!track || !track->isOpen() || impl_->closing.load()) return false;
        const auto ticks = (timestamp_us / 1000000) * 48000 +
                           (timestamp_us % 1000000) * 48000 / 1000000;
        track->sendFrame(reinterpret_cast<const rtc::byte*>(packet.data()), packet.size(),
            rtc::FrameInfo(static_cast<std::uint32_t>(ticks)));
        return true;
    } catch (...) { return false; } // Audio loss never tears down the video session.
}

bool WebRtcTransport::send_video_frame(std::span<const std::uint8_t> frame,
                                       std::uint64_t timestamp_us) noexcept {
    try {
        const auto track = impl_->current_video_track();
        if (!track || !track->isOpen() ||
            impl_->configuration.video_direction != VideoDirection::SendOnly) return false;
        track->sendFrame(reinterpret_cast<const rtc::byte*>(frame.data()), frame.size(),
            rtc::FrameInfo(std::chrono::duration<double, std::micro>(timestamp_us)));
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::configure_video_pacing(std::uint64_t bitrate_bps) noexcept {
    try {
        if (!impl_ || bitrate_bps == 0 ||
            impl_->configuration.video_direction != VideoDirection::SendOnly) return false;
        std::lock_guard lock(impl_->video_pacing_mutex);
        if (impl_->video_pacing_configured || !impl_->video_sender_handler) return false;
        const std::weak_ptr<Impl> weak_impl = impl_;
        impl_->video_pacer = std::make_shared<AdaptivePacingHandler>(
            bitrate_bps, std::chrono::milliseconds(2),
            impl_->repair_agreed ? impl_->repair : nullptr, [weak_impl] {
                if (const auto self = weak_impl.lock(); self && !self->closing.load()) {
                    invoke_callback(self->callbacks.on_video_pacing_overflow);
                }
            });
        impl_->video_sender_handler->addToChain(impl_->video_pacer);
        impl_->video_pacing_configured = true;
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::update_video_pacing(
    std::uint64_t bitrate_bps, std::chrono::milliseconds interval) noexcept {
    try {
        if (!impl_ || bitrate_bps == 0 ||
            impl_->configuration.video_direction != VideoDirection::SendOnly) return false;
        std::shared_ptr<AdaptivePacingHandler> pacer;
        {
            std::lock_guard lock(impl_->video_pacing_mutex);
            pacer = impl_->video_pacer;
        }
        if (!pacer) return false;
        pacer->update(bitrate_bps, interval);
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

WebRtcTransport::VideoPacingStatistics
WebRtcTransport::video_pacing_statistics() const noexcept {
    try {
        if (!impl_) return {};
        std::shared_ptr<AdaptivePacingHandler> pacer;
        {
            std::lock_guard lock(impl_->video_pacing_mutex);
            pacer = impl_->video_pacer;
        }
        return pacer ? pacer->statistics() : VideoPacingStatistics{};
    } catch (...) {
        return {};
    }
}

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
bool WebRtcTransport::request_video_keyframe() noexcept {
    try {
        const auto track = impl_->current_video_track();
        return track && track->isOpen() &&
            impl_->configuration.video_direction == VideoDirection::ReceiveOnly &&
            track->requestKeyframe();
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

#endif

void WebRtcTransport::close() noexcept {
    if (impl_) impl_->close();
}

bool WebRtcTransport::is_open() const noexcept {
    return impl_ && impl_->open.load();
}

WebRtcTransport::State WebRtcTransport::state() const noexcept {
    return impl_ ? impl_->connection_state.load() : State::Closed;
}

WebRtcTransport::IceState WebRtcTransport::ice_state() const noexcept {
    return impl_ ? impl_->current_ice_state.load() : IceState::Closed;
}

WebRtcTransport::GatheringState WebRtcTransport::gathering_state() const noexcept {
    return impl_ ? impl_->current_gathering_state.load() : GatheringState::New;
}

std::size_t WebRtcTransport::buffered_amount() const noexcept {
    if (!impl_) return 0;
    try {
        const auto channel = impl_->current_channel();
        return channel ? channel->bufferedAmount() : 0;
    } catch (...) {
        return 0;
    }
}

std::size_t WebRtcTransport::video_buffered_amount() const noexcept {
    if (!impl_) return 0;
    try {
        const auto channel = impl_->current_video_data_channel();
        return channel ? channel->bufferedAmount() : 0;
    } catch (...) {
        return 0;
    }
}

bool WebRtcTransport::is_video_open() const noexcept {
    return impl_ && impl_->video_open.load();
}

bool WebRtcTransport::is_video_data_open() const noexcept {
    return impl_ && impl_->video_data_open.load();
}

WebRtcTransport::Statistics WebRtcTransport::statistics() const {
    Statistics result;
    if (!impl_ || !impl_->peer_connection) return result;

    result.bytes_sent = impl_->peer_connection->bytesSent();
    result.bytes_received = impl_->peer_connection->bytesReceived();
    result.parity_sent = impl_->repair->sent.load();
    result.parity_received = impl_->repair->received.load();
    result.round_trip_time = impl_->peer_connection->rtt();

    rtc::Candidate local;
    rtc::Candidate remote;
    if (impl_->peer_connection->getSelectedCandidatePair(&local, &remote)) {
        result.local_candidate = to_public_candidate(local);
        result.remote_candidate = to_public_candidate(remote);
    }
    return result;
}

} // namespace remoe
