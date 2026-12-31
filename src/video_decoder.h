#pragma once

// The native client's counterpart to the host's `VideoEncoder` (video_encoder.h).
//
// Why this exists
// ---------------
// The client used to construct `VplAv1Decoder` by name in exactly one place, so the
// decoder had no seam: "which hardware can this machine decode with" could only be
// answered by editing code. Adding a second backend (NVIDIA NvDecoder, the whole point
// of making the PC client usable on an NVIDIA machine) needs that seam first.
//
// `VideoCodec` deliberately comes from video_encoder.h rather than being redeclared:
// the client and the host must agree on codec identity, and this is the header that
// already owns the enum plus `codec_name()` / wire mapping. Only declarations are used
// here; none of the host's encoder factories are referenced, so nothing from nvenc_*
// gets linked into the client through this include.

#include "video_encoder.h"

#include <d3d11.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace remoe {

class VideoDecoder {
public:
    using FrameCallback = std::function<void(ID3D11Texture2D*, std::uint32_t, std::uint32_t,
                                             std::uint64_t)>;
    using DiagnosticCallback = std::function<void(std::string)>;

    virtual ~VideoDecoder() = default;

    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    virtual void submit(std::span<const std::uint8_t> encoded_frame,
                        std::uint64_t timestamp_us) = 0;
    virtual void drain() = 0;
    [[nodiscard]] virtual VideoCodec codec() const noexcept = 0;
    [[nodiscard]] virtual const std::string& implementation_name() const noexcept = 0;

protected:
    VideoDecoder() = default;
};

// One row per codec, shaped like the host's `HostEncoderSupport`: a codec is available
// only when a backend actually constructed a decoder for it. Capability flags are not
// evidence — building one is.
struct DecoderSupport {
    VideoCodec codec = VideoCodec::Av1;
    bool nvidia = false; // NVIDIA NvDecoder (NVDEC)
    bool vpl = false;    // Intel oneVPL
    // ★ Media Foundation. Not a fixed hardware backend: it is whichever decoder MFTs the
    // machine actually has (Windows' built-in H264 decoder, the Store HEVC/AV1 extensions, or
    // MFTs a GPU driver registers). It is what lets an Intel-only machine decode anything at
    // all when oneVPL refuses the D3D11 device — see mf_decoder.h.
    bool mf = false;
    std::string reason;  // why nothing could be built, when unavailable
    [[nodiscard]] bool available() const noexcept { return nvidia || vpl || mf; }
};

// Every codec, in preference order, each verified by constructing a decoder for it.
// Cancellation throws between backends so a partial list is never cached.
std::vector<DecoderSupport> probe_video_decoders(ID3D11Device* device, std::stop_token stop = {});

// First backend that works for `codec`, in preference order. Throws, naming the codec and
// every backend's reason, when none does — a missing decoder must be a readable error, not
// a session that connects and then stays black.
// `stream_width` / `stream_height` are the frame size the host announced in its StreamHeader.
//
// ★★ These are NOT optional decoration. Media Foundation's H.264 decoder takes whatever
// MF_MT_FRAME_SIZE it is handed and never corrects it: measured on 2026-09-29, a placeholder
// 1920x1080 was accepted while the decoder actually produced 2560x1440 — so every derived value
// (row stride, plane offset, frame size) described the wrong buffer, and the picture came out
// sheared and tinted green. Zero means "unknown"; backends that cannot use the hint ignore it.
std::unique_ptr<VideoDecoder> create_video_decoder(
    VideoCodec codec, ID3D11Device* device, VideoDecoder::FrameCallback callback,
    VideoDecoder::DiagnosticCallback diagnostic = {}, std::uint32_t stream_width = 0,
    std::uint32_t stream_height = 0);

} // namespace remoe
