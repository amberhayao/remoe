#pragma once

#include "video_decoder.h"

#include <memory>
#include <span>
#include <string>

namespace remoe {

// NVIDIA NvDecoder backend (Video Codec SDK 13 NvDecoder over NVDEC).
//
// Why this matters: the client's only decoder used to be Intel oneVPL, filtered to
// VendorID 0x8086, so on a machine with an NVIDIA card and no Intel adapter the session
// connected and then could not show anything ("no Intel graphics adapter was found").
// This is the backend that makes the PC client usable on such a machine — including the
// development machine, whose host side already encodes AV1/H265/H264 with NVENC.
//
// Output path: decode to HOST memory (NV12) and upload into an NV12 D3D11 texture, which
// is the same texture shape the oneVPL backend hands the presenter. Deliberately avoids
// CUDA↔D3D11 interop for now: the encode side never needed CUDA (it registers a D3D11
// resource with NVENC), so interop would be entirely new code, and one extra copy per
// frame is a much smaller risk than an interop bug. Interop is a later optimisation.
class NvDecoderAdapter final : public VideoDecoder {
public:
    NvDecoderAdapter(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
                     DiagnosticCallback diagnostic = {});
    ~NvDecoderAdapter() override;

    NvDecoderAdapter(const NvDecoderAdapter&) = delete;
    NvDecoderAdapter& operator=(const NvDecoderAdapter&) = delete;

    void submit(std::span<const std::uint8_t> encoded_frame, std::uint64_t timestamp_us) override;
    void drain() override;
    [[nodiscard]] VideoCodec codec() const noexcept override { return codec_; }
    [[nodiscard]] const std::string& implementation_name() const noexcept override {
        return implementation_name_;
    }

    // True when this build was configured with a CUDA toolkit. When false, construction
    // throws immediately with a readable reason, so the factory reports "not built in"
    // instead of pretending the backend exists.
    [[nodiscard]] static bool compiled_in() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    VideoCodec codec_;
    std::string implementation_name_;
};

} // namespace remoe
