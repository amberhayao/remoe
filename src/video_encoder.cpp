#include "video_encoder.h"

#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace remoe {

#if defined(REMOE_HAS_VPL_ENCODER)
std::unique_ptr<VideoEncoder> create_vpl_encoder(
    VideoCodec, ID3D11Device*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
    protocol::VideoRateControl, std::uint32_t);
#endif

std::unique_ptr<VideoEncoder> create_preferred_av1_encoder(
    ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
#if defined(REMOE_HAS_VPL_ENCODER)
    try {
        auto encoder = create_vpl_encoder(
            VideoCodec::AV1, device, width, height, fps, bitrate_bps, rate_control, quality);
        std::cout << "Selected AV1 encoder: " << encoder->name() << '\n';
        return encoder;
    } catch (const std::exception& error) {
        std::cerr << "Intel oneVPL AV1 unavailable: " << error.what()
                  << "\nFalling back to NVIDIA NVENC AV1\n";
    }
#else
    std::cerr << "Intel oneVPL AV1 was not included in this build; "
                 "falling back to NVIDIA NVENC AV1\n";
#endif

    auto encoder = create_nvenc_encoder(
        VideoCodec::AV1, device, width, height, fps, bitrate_bps, rate_control, quality);
    std::cout << "Selected AV1 encoder: " << encoder->name() << '\n';
    return encoder;
}

std::unique_ptr<VideoEncoder> create_hardware_video_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    if (codec == VideoCodec::AV1)
        return create_preferred_av1_encoder(device, width, height, fps, bitrate_bps, rate_control, quality);
#if defined(REMOE_HAS_VPL_ENCODER)
    try {
        return create_vpl_encoder(codec, device, width, height, fps, bitrate_bps, rate_control, quality);
    } catch (const std::exception& error) {
        std::cerr << "Intel oneVPL " << video_codec_name(codec) << " unavailable: " << error.what()
                  << "\nFalling back to NVIDIA NVENC " << video_codec_name(codec) << '\n';
    }
#endif
    return create_nvenc_encoder(codec, device, width, height, fps, bitrate_bps, rate_control, quality);
}

std::unique_ptr<VideoEncoder> create_hardware_video_encoder_for_backend(
    HardwareEncoderBackend backend, VideoCodec codec, ID3D11Device* device,
    std::uint32_t width, std::uint32_t height, std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    if (backend == HardwareEncoderBackend::Nvenc) {
        return create_nvenc_encoder(codec, device, width, height, fps, bitrate_bps, rate_control, quality);
    }
#if defined(REMOE_HAS_VPL_ENCODER)
    return create_vpl_encoder(codec, device, width, height, fps, bitrate_bps, rate_control, quality);
#else
    throw std::runtime_error("Intel oneVPL encoder was not included in this build");
#endif
}

} // namespace remoe
