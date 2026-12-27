#pragma once

#include "video_encoder.h"

#include <span>

namespace remoe {

// The BGRA frame can come from a display on a different adapter than NVENC.
class CpuVideoEncoder {
public:
    virtual ~CpuVideoEncoder() = default;
    virtual std::vector<EncodedVideoFrame> encode(std::span<const std::uint8_t> bgra,
        std::uint32_t width, std::uint32_t height, std::uint32_t stride, bool force_key_frame) = 0;
    virtual std::vector<EncodedVideoFrame> drain() = 0;
    virtual bool reconfigure_bitrate(std::uint32_t bitrate_bps) = 0;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t profile_level_id() const noexcept = 0;
};

std::unique_ptr<CpuVideoEncoder> create_cpu_video_encoder(
    VideoCodec codec, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

} // namespace remoe
