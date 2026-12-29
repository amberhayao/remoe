#include "vpl_decoder.h"

#include <vpl/mfxdispatcher.h>

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace remoe {
namespace {

std::runtime_error vpl_error(const char* operation, mfxStatus status) {
    return std::runtime_error(std::string(operation) + " failed, oneVPL status " +
                              std::to_string(status));
}

void check_vpl(mfxStatus status, const char* operation) {
    if (status < MFX_ERR_NONE) throw vpl_error(operation, status);
}

void set_filter(mfxLoader loader, const char* property, mfxU32 value) {
    mfxConfig config = MFXCreateConfig(loader);
    if (!config) throw std::runtime_error("MFXCreateConfig failed");
    mfxVariant variant{};
    variant.Type = MFX_VARIANT_TYPE_U32;
    variant.Data.U32 = value;
    check_vpl(MFXSetConfigFilterProperty(config,
                                         reinterpret_cast<const mfxU8*>(property), variant),
              property);
}

// ★ switch with every enumerator and no `default`: adding a codec must be a compile-time
// error (MSVC C4062), not a silently wrong codec at runtime. Same rule as the host's RTP
// packetizer dispatch — the H265 black-screen bug was exactly this mistake in reverse.
mfxU32 vpl_codec_id(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::Av1: return MFX_CODEC_AV1;
    case VideoCodec::H265: return MFX_CODEC_HEVC;
    case VideoCodec::H264: return MFX_CODEC_AVC;
    }
    throw std::invalid_argument("codec has no oneVPL mapping");
}

const char* vpl_codec_text(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::Av1: return "AV1";
    case VideoCodec::H265: return "HEVC";
    case VideoCodec::H264: return "H.264";
    }
    return "unknown";
}

} // namespace

VplDecoder::VplDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
                       DiagnosticCallback diagnostic)
    : codec_(codec), vpl_codec_(vpl_codec_id(codec)), codec_text_(vpl_codec_text(codec)),
      storage_(4 * 1024 * 1024), callback_(std::move(callback)),
      diagnostic_(std::move(diagnostic)) {
    loader_ = MFXLoad();
    if (!loader_) {
        throw std::runtime_error("MFXLoad failed; install the Intel graphics driver/oneVPL runtime");
    }

    set_filter(loader_, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    set_filter(loader_, "mfxImplDescription.VendorID", 0x8086);
    set_filter(loader_, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    set_filter(loader_, "mfxImplDescription.mfxDecoderDescription.decoder.CodecID", vpl_codec_);
    // ★★ There is deliberately NO ApiVersion filter here any more.
    //
    // It used to demand `>= 2.2`, which the newer oneVPL GPU Runtime reports — but the older
    // Media SDK GPU Runtime reports API 1.35, and that is exactly what Gen9~Gen11 machines
    // (and any machine whose Intel driver still ships mfxhw64) install. The filter therefore
    // discarded a perfectly usable decoder before it could even be tried, and the only symptom
    // was "unavailable" with no hint that the version was the reason.
    //
    // VendorID + D3D11 acceleration + decoder-codec support already pin down what this code
    // needs; the version constraint only narrowed it wrongly. If an old runtime turns out to be
    // genuinely incompatible, MFXCreateSession fails loudly right below — which is a much
    // better outcome than silently pretending there is no Intel decoder at all.
    // (ApiVersion filter intentionally omitted — see the note above.)

    check_vpl(MFXCreateSession(loader_, 0, &session_),
              ("MFXCreateSession (Intel " + codec_text_ + " hardware decoder)").c_str());
    check_vpl(MFXVideoCORE_SetHandle(session_, MFX_HANDLE_D3D11_DEVICE,
                                     reinterpret_cast<mfxHDL>(device)),
              "MFXVideoCORE_SetHandle(D3D11)");

    mfxVersion version{};
    check_vpl(MFXQueryVersion(session_, &version), "MFXQueryVersion");
    implementation_name_ = "Intel oneVPL " + std::to_string(version.Major) + "." +
                           std::to_string(version.Minor) + " D3D11 hardware " + codec_text_;

    bitstream_.Data = storage_.data();
    bitstream_.MaxLength = static_cast<mfxU32>(storage_.size());
    bitstream_.CodecId = vpl_codec_;
    diagnose("oneVPL " + codec_text_ + " decoder session created: " + implementation_name_);
}

VplDecoder::~VplDecoder() {
    if (initialized_) MFXVideoDECODE_Close(session_);
    if (session_) MFXClose(session_);
    if (loader_) MFXUnload(loader_);
}

void VplDecoder::diagnose(std::string message) const noexcept {
    if (!diagnostic_) return;
    try {
        diagnostic_(std::move(message));
    } catch (...) {
    }
}

void VplDecoder::compact_bitstream() {
    if (bitstream_.DataOffset == 0) return;
    if (bitstream_.DataLength > 0) {
        std::memmove(storage_.data(), storage_.data() + bitstream_.DataOffset,
                     bitstream_.DataLength);
    }
    bitstream_.DataOffset = 0;
}

void VplDecoder::submit(std::span<const std::uint8_t> encoded_frame,
                        std::uint64_t timestamp_us) {
    if (encoded_frame.empty()) return;
    submitted_timestamps_.push_back(timestamp_us);
    compact_bitstream();
    const std::size_t required = static_cast<std::size_t>(bitstream_.DataLength) + encoded_frame.size();
    if (required > (std::numeric_limits<mfxU32>::max)()) {
        throw std::runtime_error(codec_text_ + " bitstream buffer exceeds oneVPL limits");
    }
    if (required > storage_.size()) {
        storage_.resize((std::max)(required, storage_.size() * 2));
        bitstream_.Data = storage_.data();
        bitstream_.MaxLength = static_cast<mfxU32>(storage_.size());
    }
    std::memcpy(storage_.data() + bitstream_.DataLength, encoded_frame.data(),
                encoded_frame.size());
    bitstream_.DataLength += static_cast<mfxU32>(encoded_frame.size());
    bitstream_.DataFlag = MFX_BITSTREAM_COMPLETE_FRAME;

    if (!initialized_) initialize_decoder();
    if (initialized_) decode_available(false);
}

void VplDecoder::initialize_decoder() {
    parameters_ = {};
    parameters_.mfx.CodecId = vpl_codec_;
    parameters_.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
    parameters_.AsyncDepth = 1;
    const mfxStatus status = MFXVideoDECODE_DecodeHeader(session_, &bitstream_, &parameters_);
    if (status == MFX_ERR_MORE_DATA) return;
    check_vpl(status, ("MFXVideoDECODE_DecodeHeader(" + codec_text_ + ")").c_str());
    parameters_.AsyncDepth = 1;
    check_vpl(MFXVideoDECODE_Init(session_, &parameters_),
              ("MFXVideoDECODE_Init(" + codec_text_ + " hardware)").c_str());
    initialized_ = true;
    diagnose("oneVPL " + codec_text_ + " decoder initialized: " +
             std::to_string(parameters_.mfx.FrameInfo.CropW) + "x" +
             std::to_string(parameters_.mfx.FrameInfo.CropH));
}

void VplDecoder::decode_available(bool draining) {
    auto busy_since = std::chrono::steady_clock::time_point{};
    auto last_busy_log = std::chrono::steady_clock::time_point{};
    for (;;) {
        mfxFrameSurface1* surface = nullptr;
        mfxSyncPoint sync = nullptr;
        const mfxStatus status = MFXVideoDECODE_DecodeFrameAsync(
            session_, draining ? nullptr : &bitstream_, nullptr, &surface, &sync);

        if (status == MFX_WRN_DEVICE_BUSY) {
            const auto now = std::chrono::steady_clock::now();
            if (busy_since == std::chrono::steady_clock::time_point{}) busy_since = now;
            if (now - busy_since >= std::chrono::milliseconds(500) &&
                (last_busy_log == std::chrono::steady_clock::time_point{} ||
                 now - last_busy_log >= std::chrono::seconds(1))) {
                last_busy_log = now;
                diagnose("oneVPL DecodeFrameAsync remains MFX_WRN_DEVICE_BUSY for " +
                    std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - busy_since).count()) + " ms");
            }
            Sleep(1);
            continue;
        }
        busy_since = {};
        if (status == MFX_ERR_MORE_DATA) break;
        if (status == MFX_ERR_MORE_SURFACE) continue;
        if (status < MFX_ERR_NONE) throw vpl_error("MFXVideoDECODE_DecodeFrameAsync", status);
        if (!surface) {
            if (status == MFX_ERR_NONE) continue;
            break;
        }
        handle_surface(surface);
    }
}

void VplDecoder::handle_surface(mfxFrameSurface1* surface) {
    struct SurfaceGuard {
        mfxFrameSurface1* surface;
        ~SurfaceGuard() {
            if (surface && surface->FrameInterface) surface->FrameInterface->Release(surface);
        }
    } guard{surface};

    mfxStatus status;
    const auto sync_started = std::chrono::steady_clock::now();
    auto last_sync_log = sync_started;
    do {
        status = surface->FrameInterface->Synchronize(surface, 1000);
        const auto now = std::chrono::steady_clock::now();
        if (status == MFX_WRN_IN_EXECUTION && now - last_sync_log >= std::chrono::seconds(1)) {
            last_sync_log = now;
            diagnose("oneVPL surface synchronization still running for " +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - sync_started).count()) + " ms");
        }
    } while (status == MFX_WRN_IN_EXECUTION);
    check_vpl(status, "mfxFrameSurfaceInterface::Synchronize");

    mfxHDL resource = nullptr;
    mfxResourceType resource_type{};
    check_vpl(surface->FrameInterface->GetNativeHandle(surface, &resource, &resource_type),
              "mfxFrameSurfaceInterface::GetNativeHandle");
    if (resource_type != MFX_RESOURCE_DX11_TEXTURE || !resource) {
        throw std::runtime_error("oneVPL returned a non-D3D11 decode surface");
    }
    const std::uint32_t width = surface->Info.CropW ? surface->Info.CropW : surface->Info.Width;
    const std::uint32_t height = surface->Info.CropH ? surface->Info.CropH : surface->Info.Height;
    const std::uint64_t timestamp_us = submitted_timestamps_.empty()
        ? 0 : submitted_timestamps_.front();
    if (!submitted_timestamps_.empty()) submitted_timestamps_.pop_front();
    const bool periodic_diagnostic = surface_count_ < 3 || surface_count_ % 60 == 0;
    ++surface_count_;
    if (periodic_diagnostic) {
        diagnose("oneVPL " + codec_text_ + " surface ready: " + std::to_string(width) + "x" +
                 std::to_string(height) + ", timestamp_us=" + std::to_string(timestamp_us));
    }
    const auto callback_started = std::chrono::steady_clock::now();
    callback_(static_cast<ID3D11Texture2D*>(resource), width, height, timestamp_us);
    const auto callback_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - callback_started).count();
    if (periodic_diagnostic || callback_ms >= 50) {
        diagnose("D3D11 presentation callback returned: timestamp_us=" +
                 std::to_string(timestamp_us) + ", elapsed_ms=" +
                 std::to_string(callback_ms));
    }
}

void VplDecoder::drain() {
    if (initialized_) decode_available(true);
}

namespace {

// Local hex helper: keeps <cstdio> out of this file just for one format string.
std::string hex32(std::uint32_t value) {
    static const char* const digits = "0123456789ABCDEF";
    std::string out = "0x";
    bool started = false;
    for (int shift = 28; shift >= 0; shift -= 4) {
        const unsigned nibble = (value >> shift) & 0xF;
        if (nibble != 0 || started || shift == 0) {
            started = true;
            out += digits[nibble];
        }
    }
    return out;
}

} // namespace

std::string describe_vpl_implementations(ID3D11Device* device) {
    std::string report;

    // ── Part 1: everything the dispatcher knows about, with NO filters applied ─────────
    {
        mfxLoader loader = MFXLoad();
        if (loader == nullptr) {
            report += "  MFXLoad() with no filters failed — no oneVPL runtime is installed.\r\n";
        } else {
            report += "  dispatcher enumerates (no filters):\r\n";
            int found = 0;
            for (mfxU32 index = 0; index < 16; ++index) {
                mfxImplDescription* description = nullptr;
                const mfxStatus status = MFXEnumImplementations(
                    loader, index, MFX_IMPLCAPS_IMPLDESCSTRUCTURE,
                    reinterpret_cast<mfxHDL*>(&description));
                if (status != MFX_ERR_NONE || description == nullptr) break;
                ++found;
                report += "    [" + std::to_string(index) + "] Impl=" +
                          std::to_string(description->Impl) +
                          " Vendor=" + hex32(description->VendorID) +
                          " API=" + std::to_string(description->ApiVersion.Major) + "." +
                          std::to_string(description->ApiVersion.Minor) +
                          " Accel=" + hex32(description->AccelerationMode) + "\r\n";
                MFXDispReleaseImplDescription(loader, description);
            }
            if (found == 0) {
                report += "    (nothing enumerable — a legacy runtime often does not implement\r\n"
                          "     MFXEnumImplementations at all; see the session attempts below)\r\n";
            }
            MFXUnload(loader);
        }
    }

    // ── Part 2: with the client's own filters, try every matching index ────────────────
    // This is the part that answers the question when enumeration comes back empty: a
    // legacy runtime may refuse to describe itself yet still create a session.
    report += "  with the client's filters (VendorID 0x8086 + D3D11 + HEVC), per index:\r\n";
    {
        mfxLoader loader = MFXLoad();
        if (loader == nullptr) {
            report += "    MFXLoad() failed.\r\n";
        } else {
            try {
                set_filter(loader, "mfxImplDescription.VendorID", 0x8086);
                set_filter(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
                set_filter(loader, "mfxImplDescription.mfxDecoderDescription.decoder.CodecID",
                           MFX_CODEC_HEVC);
            } catch (const std::exception& error) {
                report += std::string("    filter setup failed: ") + error.what() + "\r\n";
            }

            int usable = 0;
            for (mfxU32 index = 0; index < 8; ++index) {
                mfxSession session = nullptr;
                const mfxStatus created = MFXCreateSession(loader, index, &session);
                if (created != MFX_ERR_NONE) {
                    report += "    [" + std::to_string(index) +
                              "] MFXCreateSession -> " + std::to_string(created) + "\r\n";
                    break;
                }
                mfxVersion version{};
                MFXQueryVersion(session, &version);
                const mfxStatus handled =
                    MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE,
                                           reinterpret_cast<mfxHDL>(device));
                report += "    [" + std::to_string(index) + "] session ok (API " +
                          std::to_string(version.Major) + "." + std::to_string(version.Minor) +
                          "), SetHandle(D3D11) -> " + std::to_string(handled);
                if (handled == MFX_ERR_NONE) {
                    report += "   <= USABLE via D3D11";
                    ++usable;
                }
                report += "\r\n";
                MFXClose(session);
            }
            report += "    usable implementations: " + std::to_string(usable) + "\r\n";
            MFXUnload(loader);
        }
    }

    return report;
}

} // namespace remoe
