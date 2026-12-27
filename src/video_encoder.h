#pragma once

#include "encoded_video_frame.h"
#include "encoder_recovery.h"
#include "video_codec.h"

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace remoe {

class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;

    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    [[nodiscard]] virtual ID3D11Texture2D* input_texture() = 0;
    [[nodiscard]] virtual ID3D11Device* device() const noexcept = 0;
    virtual void discard_input() noexcept = 0;
    virtual std::vector<EncodedVideoFrame> encode(bool force_key_frame) = 0;
    virtual std::vector<EncodedVideoFrame> drain() = 0;
    // Updates a running CBR session. Returns false for fixed-quality encoders
    // or implementations that cannot change rate without being recreated.
    virtual bool reconfigure_bitrate(std::uint32_t bitrate_bps) = 0;
    [[nodiscard]] virtual HardwareEncoderBackend backend() const noexcept = 0;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t profile_level_id() const noexcept { return 0; }

protected:
    VideoEncoder() = default;
};

std::unique_ptr<VideoEncoder> create_nvenc_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality);

// Tries Intel oneVPL hardware AV1 first. If no compatible Intel implementation
// can initialize on this D3D11 device, falls back to NVIDIA NVENC AV1.
std::unique_ptr<VideoEncoder> create_preferred_av1_encoder(
    ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

std::unique_ptr<VideoEncoder> create_hardware_video_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

std::unique_ptr<VideoEncoder> create_hardware_video_encoder_for_backend(
    HardwareEncoderBackend backend, VideoCodec codec, ID3D11Device* device,
    std::uint32_t width, std::uint32_t height, std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality);

} // namespace remoe
