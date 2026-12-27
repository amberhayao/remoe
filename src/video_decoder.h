#pragma once

#include "video_codec.h"

#include <d3d11.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace remoe {

class VideoDecoder {
public:
    // The texture is borrowed and consumed synchronously by the decode thread.
    using FrameCallback = std::function<void(ID3D11Texture2D*, std::uint32_t, std::uint32_t,
                                             std::uint64_t)>;
    using DiagnosticCallback = std::function<void(std::string)>;

    virtual ~VideoDecoder() = default;
    virtual void submit(std::span<const std::uint8_t> frame, std::uint64_t timestamp_us) = 0;
    virtual void drain() = 0;
    [[nodiscard]] virtual const std::string& implementation_name() const noexcept = 0;
};

// An empty callback probes backend availability, not whether a particular stream decodes.
// A real session supplies the validated StreamHeader dimensions (required by some MFTs).
std::unique_ptr<VideoDecoder> create_video_decoder(
    VideoCodec codec, ID3D11Device* device, VideoDecoder::FrameCallback callback,
    VideoDecoder::DiagnosticCallback diagnostic = {}, std::uint32_t stream_width = 0,
    std::uint32_t stream_height = 0);

} // namespace remoe
