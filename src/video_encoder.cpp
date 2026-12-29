#include "video_encoder.h"

#include <algorithm>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace remoe {

#if defined(REMOE_HAS_VPL_ENCODER)
// Provided by vpl_encoder.cpp — compiled into the desktop-duplication target only, and only when
// libvpl was found at configure time.
//
// ★ These declarations must sit in `remoe`, **not** in the anonymous namespace below: a declaration
//   inside an anonymous namespace mangles to `remoe::{anonymous}::create_vpl_encoder`, which never
//   matches the definition in vpl_encoder.cpp — the linker then reports "unresolved external" for a
//   function that plainly exists. (Same family of mistake as putting a definition in the wrong
//   translation unit: the linker message points at the symbol, never at what is actually wrong.)
std::unique_ptr<VideoEncoder> create_vpl_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality);
std::vector<VideoCodec> probe_vpl_encoders(ID3D11Device* device, std::uint32_t width,
                                           std::uint32_t height);
#endif

namespace {

/**
 * Prefers Intel oneVPL, falls back to NVIDIA NVENC — for **every** codec.
 *
 * The Intel path is worth trying first even on a machine whose iGPU is disabled: when the driver
 * does provide oneVPL, encoding on the iGPU leaves the discrete GPU free for whatever is being
 * streamed. When it does not, the failure is logged with the codec name *and* the reason, and NVENC
 * takes over — an unavailable back end must never be mistaken for an unavailable codec.
 */
std::unique_ptr<VideoEncoder> create_preferred_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
#if defined(REMOE_HAS_VPL_ENCODER)
    try {
        auto encoder = create_vpl_encoder(codec, device, width, height, fps, bitrate_bps,
                                          rate_control, quality);
        std::cout << "Selected " << codec_name(codec) << " encoder: " << encoder->name() << '\n';
        return encoder;
    } catch (const std::exception& error) {
        std::cerr << "Intel oneVPL " << codec_name(codec) << " unavailable: " << error.what()
                  << "\nFalling back to NVIDIA NVENC " << codec_name(codec) << "\n";
    }
#else
    std::cerr << "Intel oneVPL " << codec_name(codec)
              << " was not included in this build; falling back to NVIDIA NVENC "
              << codec_name(codec) << "\n";
#endif

    auto encoder = create_nvenc_encoder(codec, device, width, height, fps, bitrate_bps,
                                        rate_control, quality);
    std::cout << "Selected " << codec_name(codec) << " encoder: " << encoder->name() << '\n';
    return encoder;
}

} // namespace

std::unique_ptr<VideoEncoder> create_video_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    return create_preferred_encoder(codec, device, width, height, fps, bitrate_bps,
                                    rate_control, quality);
}

std::vector<HostEncoderSupport> probe_host_encoders(ID3D11Device* device, std::uint32_t width,
                                                    std::uint32_t height) {
    std::cout << "encoder capability probe (host side):\n";
    const auto nvenc = probe_nvenc_encoders(device, width, height);
#if defined(REMOE_HAS_VPL_ENCODER)
    const auto vpl = probe_vpl_encoders(device, width, height);
#else
    const std::vector<VideoCodec> vpl;
    std::cout << "  oneVPL: not included in this build\n";
#endif

    std::vector<HostEncoderSupport> support;
    support.reserve(3);
    // Fixed preference order (AV1 → H265 → H264), so callers can take the first available entry
    // without having to know the policy themselves.
    for (const VideoCodec codec : {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264}) {
        HostEncoderSupport entry;
        entry.codec = codec;
        entry.nvenc = std::find(nvenc.begin(), nvenc.end(), codec) != nvenc.end();
        entry.onvpl = std::find(vpl.begin(), vpl.end(), codec) != vpl.end();
        support.push_back(entry);
    }

    std::cout << "  -> host can encode:";
    bool any = false;
    for (const auto& entry : support) {
        if (!entry.available()) continue;
        std::cout << ' ' << codec_name(entry.codec);
        any = true;
    }
    if (!any) std::cout << " (nothing)";
    std::cout << '\n';
    return support;
}

// ── CPU-input encoders live in cpu_av1_encoder.cpp, NOT here ─────────────────────────────────────
// `remoe_host` (desktop duplication) compiles video_encoder.cpp and nvenc_encoder.cpp but **not**
// cpu_av1_encoder.cpp, and `remoe_host_gdi` is the mirror image. Putting both factories in one
// translation unit therefore links neither binary — the linker error names the factory, not the
// build-system split, which is worth remembering before "simplifying" this again.
// (The declaration itself is in video_encoder.h; only the definition belongs to the GDI target.)

} // namespace remoe
