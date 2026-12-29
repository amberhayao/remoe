#include "paired_audio_receive.h"

#include <cstdlib>
#include <iostream>

namespace {

using remoe::paired_audio_receive_detail::Direction;
using remoe::paired_audio_receive_detail::ReceiveState;
using remoe::paired_audio_receive_detail::kOpusPayload;
using remoe::paired_audio_receive_detail::offer;
using remoe::paired_audio_receive_detail::select_answer;

void check(bool result, const char* message) {
    if (!result) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

rtc::Description video_answer() {
    rtc::Description answer("", rtc::Description::Type::Answer);
    rtc::Description::Video video("video", Direction::SendOnly);
    video.addAV1Codec(96);
    answer.addMedia(std::move(video));
    return answer;
}

rtc::Description::Media& media_at(rtc::Description& answer, int index) {
    return *std::get<rtc::Description::Media*>(answer.media(index));
}

void check_video(rtc::Description& answer) {
    auto& video = media_at(answer, 0);
    check(video.mid() == "video" && video.direction() == Direction::SendOnly &&
          !video.isRemoved() && video.hasPayloadType(96), "audio must not modify the video m-line");
}

void answer_rejected(rtc::Description::Audio audio) {
    auto answer = video_answer();
    answer.addMedia(std::move(audio));
    check(select_answer(answer, 96000) == 0, "bad audio must not negotiate");
    const auto& line = media_at(answer, 1);
    check(answer.mediaCount() == 2 && line.mid() == "audio" &&
          line.isRemoved() && line.direction() == Direction::Inactive,
          "rejected audio must preserve m-line order and MID");
    check_video(answer);
}

rtc::message_ptr rtp_packet(std::uint32_t timestamp, std::size_t payload_length) {
    rtc::binary packet(12 + payload_length, std::byte{0x3f});
    packet[0] = std::byte{0x80};  // RTP v2, no CSRC or extension.
    packet[1] = static_cast<std::byte>(kOpusPayload);
    packet[2] = std::byte{0};
    packet[3] = std::byte{1};
    for (unsigned i = 0; i != 4; ++i) {
        packet[4 + i] = static_cast<std::byte>((timestamp >> (8u * (3u - i))) & 0xffu);
    }
    return rtc::make_message(std::move(packet));
}

} // namespace

int main() {
    constexpr std::uint32_t bitrate = 96000;
    const auto local = offer(bitrate);
    const auto* opus = local.rtpMap(kOpusPayload);
    check(local.mid() == "audio" && local.direction() == Direction::RecvOnly &&
          opus && opus->format == "opus" && opus->clockRate == 48000 &&
          opus->encParams == "2" && opus->fmtps == std::vector<std::string>{remoe::opus_fmtp(bitrate)},
          "offer must match the shipped Opus recvonly SDP parameters");

    auto missing = video_answer();
    check(select_answer(missing, bitrate) == 0 && missing.mediaCount() == 1,
          "missing audio must not modify the answer");
    check_video(missing);

    auto accepted = video_answer();
    rtc::Description::Audio good("audio", Direction::SendOnly);
    good.addOpusCodec(kOpusPayload, remoe::opus_fmtp(64000));
    accepted.addMedia(std::move(good));
    check(select_answer(accepted, bitrate) == 64000 && !media_at(accepted, 1).isRemoved(),
          "answer can select a lower valid bitrate");
    check_video(accepted);

    rtc::Description::Audio rejected("audio", Direction::Inactive);
    rejected.addOpusCodec(kOpusPayload, remoe::opus_fmtp(bitrate));
    rejected.markRemoved();
    answer_rejected(std::move(rejected));

    rtc::Description::Audio too_high("audio", Direction::SendOnly);
    too_high.addOpusCodec(kOpusPayload, remoe::opus_fmtp(128000));
    answer_rejected(std::move(too_high));

    rtc::Description::Audio malformed("audio", Direction::SendOnly);
    malformed.addOpusCodec(kOpusPayload, "maxaveragebitrate=oops");
    answer_rejected(std::move(malformed));

    rtc::Description::Audio wrong_payload("audio", Direction::SendOnly);
    wrong_payload.addOpusCodec(112, remoe::opus_fmtp(bitrate));
    answer_rejected(std::move(wrong_payload));

    auto depacketizer = remoe::paired_audio_receive_detail::make_depacketizer();
    std::vector<std::pair<std::vector<std::uint8_t>, std::uint32_t>> frames;
    ReceiveState state([&](auto bytes, auto timestamp) {
        frames.emplace_back(std::move(bytes), timestamp);
    });
    auto receive_rtp = [&](std::uint32_t timestamp, std::size_t size) {
        rtc::message_vector packets{rtp_packet(timestamp, size)};
        depacketizer->incomingChain(packets, [](rtc::message_ptr) {});
        for (const auto& packet : packets) {
            if (packet->frameInfo) state.deliver(*packet, packet->frameInfo->timestamp);
        }
    };
    receive_rtp(17u, 3);
    check(frames.empty(), "no frames before the audio answer is accepted");
    state.bitrate = 64000;
    receive_rtp(0xfffffff0u, 3);
    receive_rtp(0x10u, remoe::kAudioMaxPacketBytes);
    receive_rtp(0x20u, 0);
    receive_rtp(0x30u, remoe::kAudioMaxPacketBytes + 1);
    check(frames.size() == 2 && frames[0].first == std::vector<std::uint8_t>{0x3f, 0x3f, 0x3f} &&
          frames[0].second == 0xfffffff0u && frames[1].second == 0x10u &&
          frames[1].first.size() == remoe::kAudioMaxPacketBytes,
          "valid Opus payload and 32-bit RTP timestamp must pass unchanged");
    state.closed = true;
    receive_rtp(0x40u, 3);
    check(frames.size() == 2, "no callbacks after audio is disabled");
}
