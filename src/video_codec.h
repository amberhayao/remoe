#pragma once

#include "protocol.h"

#include <initializer_list>
#include <optional>
#include <string_view>
#include <vector>

namespace remoe {

enum class VideoCodec { H264, AV1, H265 };

constexpr std::string_view video_codec_name(VideoCodec codec) noexcept {
    switch (codec) {
    case VideoCodec::H264: return "H264";
    case VideoCodec::AV1: return "AV1";
    case VideoCodec::H265: return "H265";
    }
    return {};
}

constexpr std::uint32_t video_codec_wire_value(VideoCodec codec) noexcept {
    switch (codec) {
    case VideoCodec::H264: return protocol::kCodecH264;
    case VideoCodec::AV1: return protocol::kCodecAv1;
    case VideoCodec::H265: return protocol::kCodecH265;
    }
    return 0;
}

struct VideoCodecs {
    // Unmarked SDP uses the same fixed codec as before. In a marked offer,
    // candidates are in receiver preference order; a host uses them as an allowlist.
    VideoCodec legacy = VideoCodec::AV1;
    std::optional<std::vector<VideoCodec>> candidates;

    VideoCodecs() = default;
    VideoCodecs(VideoCodec codec) : legacy(codec) {}
    VideoCodecs(VideoCodec codec, std::initializer_list<VideoCodec> codecs)
        : legacy(codec), candidates(std::in_place, codecs) {}
};

} // namespace remoe
