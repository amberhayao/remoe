#pragma once

#include "video_decoder.h"

#include <vpl/mfxdispatcher.h>
#include <vpl/mfxvideo.h>

#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <vector>

namespace remoe {

// Intel oneVPL hardware decoder — one instance per codec (AV1 / HEVC / H.264), selected by
// the constructor. Kept behind `VideoDecoder` so the backend order in video_decoder.cpp can
// change (P2 inserts NVIDIA NvDecoder ahead of it) without touching this class.
//
// This is the backend that makes the client Intel-bound: the session is filtered to
// VendorID 0x8086, so on an NVIDIA-only machine construction fails with
// "no Intel graphics adapter was found" — which is an honest error, and the reason the
// client needs a second backend at all.
class VplDecoder final : public VideoDecoder {
public:
    VplDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
               DiagnosticCallback diagnostic = {});
    ~VplDecoder() override;

    VplDecoder(const VplDecoder&) = delete;
    VplDecoder& operator=(const VplDecoder&) = delete;

    void submit(std::span<const std::uint8_t> encoded_frame, std::uint64_t timestamp_us) override;
    void drain() override;
    [[nodiscard]] VideoCodec codec() const noexcept override { return codec_; }
    [[nodiscard]] const std::string& implementation_name() const noexcept override {
        return implementation_name_;
    }

private:
    void initialize_decoder();
    void decode_available(bool draining);
    void handle_surface(mfxFrameSurface1* surface);
    void compact_bitstream();
    void diagnose(std::string message) const noexcept;

    VideoCodec codec_;
    mfxU32 vpl_codec_ = 0;   // MFX_CODEC_AV1 / MFX_CODEC_HEVC / MFX_CODEC_AVC
    std::string codec_text_; // "AV1" / "HEVC" / "H.264", for logs and error messages
    mfxLoader loader_ = nullptr;
    mfxSession session_ = nullptr;
    mfxVideoParam parameters_{};
    mfxBitstream bitstream_{};
    std::vector<mfxU8> storage_;
    FrameCallback callback_;
    DiagnosticCallback diagnostic_;
    std::deque<std::uint64_t> submitted_timestamps_;
    std::string implementation_name_;
    std::uint64_t surface_count_ = 0;
    bool initialized_ = false;
};

// One-off diagnostic used by `--list-decoders`: what does the oneVPL dispatcher ACTUALLY
// have, and can any of it accept a D3D11 device?
//
// Why this exists: on a Gen9.5 machine (i3-9100 / UHD 630) the Intel driver ships the legacy
// Media SDK GPU Runtime (API 1.35) rather than the modern oneVPL GPU Runtime (API 2.x). Our
// filters (VendorID 0x8086 + D3D11 + codec) then match *something* — session creation
// succeeds — but MFXVideoCORE_SetHandle(MFX_HANDLE_D3D11_DEVICE) fails with **-16**, and
// mfxvideo.h documents -16 (MFX_ERR_UNDEFINED_BEHAVIOR) for exactly that call as
// "Specified handle type not found".
//
// Which implementation matched is invisible from the outside, and guessing is not evidence.
// So this enumerates what the dispatcher knows, then tries a session on every matching
// index and reports the status of each step.
std::string describe_vpl_implementations(ID3D11Device* device);

} // namespace remoe
