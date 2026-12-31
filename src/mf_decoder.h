#pragma once

#include "video_decoder.h"

#include <memory>
#include <span>
#include <string>

namespace remoe {

// Media Foundation decoder backend — the one that works where Intel's oneVPL cannot, and the
// one that adapts to whatever the machine actually has.
//
// Why this exists (2026-09-29, decided by measurement rather than by guesswork)
// -----------------------------------------------------------------------------
// On the target machine (i3-9100 / UHD 630) the oneVPL dispatcher enumerated three **HARDWARE**
// implementations, all VendorID 0x8086, all reporting API **1.35** — the legacy Media SDK GPU
// Runtime. Every one of them created a session and then rejected
// `MFXVideoCORE_SetHandle(MFX_HANDLE_D3D11_DEVICE, …)` with **-16** (*"Specified handle type not
// found"*, mfxvideo.h). They advertise `MFX_ACCEL_MODE_VIA_D3D11` and then refuse a D3D11
// device. The modern oneVPL GPU Runtime does not cover Gen9 at all, and the legacy runtime does
// not interoperate with the 2.x dispatcher. ⇒ **No Intel hardware path on that machine, at that
// driver version.**
//
// Media Foundation is what remains, and it is arguably the better fit:
//   * it ships with Windows — no vendor runtime to install or version-match;
//   * it adapts per machine: whichever decoder MFTs exist (built-in, Store extensions, or ones
//     the GPU driver registers) are exactly what this backend can decode. That is the same
//     shape as the codec negotiation itself, so no per-GPU special case is needed.
//
// Measured with `probe_mft.exe` on the target machine: `Microsoft H264 Video Decoder MFT`
// decodes H264 → NV12; HEVC and AV1 need the Store extensions (paid HEVC / free AV1), which
// that machine did not have. On a machine that has them this backend covers all three codecs.
//
// Output shape is identical to the NVIDIA backend: **NV12 in SYSTEM memory**, uploaded into an
// NV12 D3D11 texture through the same staging + Map(RowPitch) + CopyResource path.
class MfVideoDecoder final : public VideoDecoder {
public:
    // `stream_width` / `stream_height` come from the host's StreamHeader, and they MUST be
    // passed through. This decoder takes MF_MT_FRAME_SIZE at face value and never corrects it:
    // measured on 2026-09-29, a placeholder 1920x1080 was accepted while the decoder actually
    // produced 2560x1440, so the stride and both plane offsets described the wrong buffer and the
    // picture was sheared and green. Zero means "unknown" — a placeholder is then used and the
    // framing is corrected only if the decoder reports a stream change.
    MfVideoDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
                   DiagnosticCallback diagnostic = {}, std::uint32_t stream_width = 0,
                   std::uint32_t stream_height = 0);
    ~MfVideoDecoder() override;

    MfVideoDecoder(const MfVideoDecoder&) = delete;
    MfVideoDecoder& operator=(const MfVideoDecoder&) = delete;

    void submit(std::span<const std::uint8_t> encoded_frame, std::uint64_t timestamp_us) override;
    void drain() override;
    [[nodiscard]] VideoCodec codec() const noexcept override { return codec_; }
    [[nodiscard]] const std::string& implementation_name() const noexcept override {
        return implementation_name_;
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    VideoCodec codec_;
    std::string implementation_name_;
};

// True when Media Foundation started successfully (MFStartup runs once per process).
// Used by the decoder probe so an unavailable backend can say *why* it is unavailable.
bool mf_available();

// The name of the MFT this build would pick for `codec`, or an empty string when none can be
// configured. Separated from the class so `--list-decoders` can report it without holding a
// decoder open.
std::string mf_decoder_name(VideoCodec codec);

} // namespace remoe
