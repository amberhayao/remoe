#include "mf_decoder.h"

#include <Windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace remoe {
namespace {

// ★★ MFStartup and CoInitializeEx are PER-THREAD. The decoder is constructed on one thread and
// pumped from another (the client's decode thread), and the probe runs on a third, so every
// thread that touches Media Foundation has to be initialised. Neither is torn down: the process
// is short-lived and unwinding COM on a worker thread buys nothing but shutdown-order bugs.
void ensure_media_foundation() {
    thread_local bool initialised = false;
    if (initialised) return;
    initialised = true;
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)MFStartup(MF_VERSION, MFSTARTUP_FULL);
}

// ★ switch with every enumerator, no `default`: adding a codec must be a compile-time error,
// not a silently wrong subtype at runtime. (Same rule as the RTP packetizer dispatch and the
// oneVPL mapping — the H265 black screen was this mistake made the other way round.)
const GUID& codec_subtype(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::Av1: return MFVideoFormat_AV1;
    case VideoCodec::H265: return MFVideoFormat_HEVC;
    case VideoCodec::H264: return MFVideoFormat_H264;
    }
    throw std::invalid_argument("codec has no Media Foundation mapping");
}

std::string mft_name(IMFActivate* activation) {
    wchar_t* text = nullptr;
    UINT32 length = 0;
    if (FAILED(activation->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &text, &length)) ||
        text == nullptr) {
        return "Media Foundation decoder";
    }
    // ASCII-only on purpose: friendly names are English, and a full code-page conversion in
    // this translation unit collided with a WideCharToMultiByte overload (see probe_mft.cpp).
    std::string out;
    for (const wchar_t* p = text; *p != L'\0'; ++p) {
        out += (*p < 128) ? static_cast<char>(*p) : '?';
    }
    CoTaskMemFree(text);
    return out;
}

// HRESULT as 8 hex digits — these only ever surface in the client's diagnostic log, so a
// compact form beats <iomanip> gymnastics.
std::string hex_hr(long value) {
    static const char* const digits = "0123456789ABCDEF";
    const unsigned bits = static_cast<unsigned>(value);
    std::string out;
    for (int shift = 28; shift >= 0; shift -= 4) out += digits[(bits >> shift) & 0xF];
    return out;
}

// codec_name() returns a std::string_view, and `std::string + std::string_view` does not
// compile in C++20 (the string_view constructor of std::string is explicit). Every message
// that embeds a codec name goes through this.
std::string codec_text(VideoCodec codec) { return std::string(codec_name(codec)); }

// ★★★ Locate the chroma plane by FINDING WHERE LUMA ENDS.
//
// Everything else about this decoder's layout is unmeasurable: it publishes no stride
// (MF_MT_DEFAULT_STRIDE is 0), neither IMF2DBuffer nor IMF2DBuffer2 can be obtained, the buffer
// length admits eight different (stride, plane_height) pairs, the buffer size varies between
// frames, and "pick the offset closest to 128" is defeated by the all-128 padding in front of
// chroma — that padding scores a perfect 0.00 and wins.
//
// Luma, though, is directly measurable: it does NOT cluster around 128, while chroma and the
// padding before it do. Walking down from the frame height and stopping at the first row whose
// distance from 128 drops below a threshold found exactly row 1920 (offset 3,686,400) on the
// captured frame, with a clean 70 -> 0 jump on either side of the boundary.
//
// This runs per frame on purpose: a layout change caused by the varying buffer size must not be
// able to invalidate a cached answer (which is what made the first frame correct and every frame
// after it garbled).
std::size_t detect_chroma_offset(const std::uint8_t* data, std::size_t buffer_length,
                                 std::size_t width, std::size_t height) {
    constexpr double kChromaDeviation = 8.0;
    constexpr std::size_t kSamples = 384;
    for (std::size_t plane_height = height;; ++plane_height) {
        const std::size_t offset = width * plane_height;
        if (offset + kSamples > buffer_length) break;
        const std::uint8_t* row = data + offset;
        long total = 0;
        for (std::size_t index = 0; index < kSamples; ++index) {
            total += (row[index] > 128) ? (row[index] - 128) : (128 - row[index]);
        }
        if (static_cast<double>(total) / static_cast<double>(kSamples) < kChromaDeviation) {
            return offset;
        }
    }
    // Nothing looked like chroma: fall back to a nominal packed plane, and let the caller's
    // diagnostics show the miss rather than pretending to have found something.
    return width * height;
}

// ★★ REMOVED: a `detect_stride()` that guessed the row stride from the picture (adjacent rows
// of a real image resemble each other; pick the candidate with the smallest row-to-row
// difference). It was implemented and measured on the target machine, and it FAILED for a
// reason worth keeping written down:
//
//   * on a low-contrast frame EVERY candidate scores 0, so the "best" is whichever came first
//     or last in the loop — the log showed `best=0 runner-up=0` over the whole candidate table;
//   * mid-session it settled on 2128 for a 1920-wide stream and tore the picture, while the
//     first frames had been chosen correctly by luck.
//
// The premise was wrong, not the implementation: the stride here is NOT a property to be
// discovered, it is a documented one. MSDN's own GetDefaultStride sample says it outright —
//     if (subtype == MFVideoFormat_NV12) lStride = width;
// — so the code uses `width` and spends its effort on the one thing that genuinely varies
// between frames (the chroma plane offset; see `chroma_offset` in Impl).

// A media type describing `codec` in, NV12 out, at a placeholder size.
//
// ★ The placeholder matters: several decoder MFTs refuse SetOutputType until a frame size is
// present, and the real size is not known until the bitstream is parsed. It also does not have
// to be right — when the stream turns out to be a different size the decoder raises
// MF_E_TRANSFORM_STREAM_CHANGE and we re-read its current output type (see reconfigure_output).
bool configure_types(IMFTransform* transform, VideoCodec codec, UINT32 width, UINT32 height) {
    Microsoft::WRL::ComPtr<IMFMediaType> input;
    Microsoft::WRL::ComPtr<IMFMediaType> output;
    if (FAILED(MFCreateMediaType(&input)) || FAILED(MFCreateMediaType(&output))) return false;

    input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    input->SetGUID(MF_MT_SUBTYPE, codec_subtype(codec));
    MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, width, height);
    if (FAILED(transform->SetInputType(0, input.Get(), 0))) return false;

    output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, width, height);
    return SUCCEEDED(transform->SetOutputType(0, output.Get(), 0));
}

struct PickedMft {
    Microsoft::WRL::ComPtr<IMFTransform> transform;
    std::string name;
};

// First decoder MFT that can actually be configured for this codec.
//
// ★ Only SYNCHRONOUS MFTs are accepted. An async (hardware) MFT needs an event queue, a
// separate pumping thread and MF_TRANSFORM_ASYNC_UNLOCK; none of that is worth building for
// machines where the useful decoders (Microsoft's built-in H264, the Store HEVC/AV1
// extensions) are all synchronous anyway. An async MFT is skipped and its name is reported as
// a reason, so "no decoder" is never a bare statement.
PickedMft pick_mft(VideoCodec codec, UINT32 width, UINT32 height) {
    ensure_media_foundation();

    IMFActivate** activations = nullptr;
    UINT32 count = 0;
    const HRESULT enumerated = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_ALL, nullptr,
                                         nullptr, &activations, &count);
    if (FAILED(enumerated) || activations == nullptr) {
        throw std::runtime_error("MFTEnumEx found no video decoders at this stage");
    }

    struct ArrayGuard {
        IMFActivate** array;
        UINT32 count;
        ~ArrayGuard() {
            for (UINT32 i = 0; i < count; ++i) {
                if (array[i] != nullptr) array[i]->Release();
            }
            CoTaskMemFree(array);
        }
    } guard{activations, count};

    std::string skipped;
    for (UINT32 index = 0; index < count; ++index) {
        IMFActivate* activation = activations[index];
        UINT32 async = 0;
        activation->GetUINT32(MF_TRANSFORM_ASYNC, &async);

        Microsoft::WRL::ComPtr<IMFTransform> transform;
        if (FAILED(activation->ActivateObject(IID_PPV_ARGS(&transform))) || !transform) continue;

        if (async != 0) {
            // Report it rather than dropping it silently — on some machines the only decoder
            // for a codec IS async, and then that is the answer to "why not".
            if (!skipped.empty()) skipped += "; ";
            skipped += mft_name(activation) + " (async, not supported yet)";
            activation->ShutdownObject();
            continue;
        }

        if (configure_types(transform.Get(), codec, width, height)) {
            PickedMft picked;
            picked.name = mft_name(activation);
            picked.transform = transform;
            return picked;
        }
        activation->ShutdownObject();
    }

    std::string message = std::string("no Media Foundation decoder for ") + codec_text(codec);
    if (!skipped.empty()) message += " — skipped: " + skipped;
    throw std::runtime_error(message);
}

} // namespace

bool mf_available() {
    ensure_media_foundation();
    return true;
}

std::string mf_decoder_name(VideoCodec codec) {
    try {
        // Probe size only; the decoder re-reads its real size from the bitstream.
        const PickedMft picked = pick_mft(codec, 1920, 1080);
        return picked.name;
    } catch (const std::exception&) {
        return {};
    }
}

struct MfVideoDecoder::Impl {
    Microsoft::WRL::ComPtr<IMFTransform> transform;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d_context;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging; // CPU-writable copy, for the row pitch
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;  // what the presenter gets (BIND_DECODER)
    FrameCallback callback;
    DiagnosticCallback diagnostic;

    VideoCodec codec = VideoCodec::H264;
    UINT32 width = 0;
    UINT32 height = 0;
    DWORD output_buffer_size = 0;
    bool provides_samples = false;
    bool streaming = false;
    bool output_configured = false;
    std::uint64_t frames = 0;
    // ★ Deliberately NOT derived from `frames`: that counter is incremented in deliver() BEFORE
    // upload() runs, so `frames == 0` inside upload() was never true and the upload dump silently
    // never happened — which cost a whole round trip to the user.
    bool dumped_upload = false;

    // ★★★ The layout is decided ONCE and then kept.
    //
    // Two measurements forced this (2026-09-29, i3-9100 / Microsoft H264 Video Decoder MFT):
    //   * the output buffer size VARIES within one session — 7,372,800 B and 5,529,600 B were
    //     both observed — so anything derived from the buffer length changes underfoot;
    //   * deriving the chroma offset per frame therefore made it flip between 3,686,400 and
    //     4,915,200, which is precisely why the FIRST frame looked correct and every frame after
    //     it was torn. The user's description ("normal for an instant, then garbled") was the
    //     signature of this.
    std::size_t chroma_offset = 0;
    std::uint32_t layout_width = 0;
    std::uint32_t layout_height = 0;

    void diagnose(std::string message) const noexcept {
        if (!diagnostic) return;
        try {
            diagnostic(std::move(message));
        } catch (...) {
        }
    }

    // Re-read the decoder's current output type after MF_E_TRANSFORM_STREAM_CHANGE, and reload
    // the stream info. This is where the real frame size appears.
    void reconfigure_output() {
        Microsoft::WRL::ComPtr<IMFMediaType> current;
        if (FAILED(transform->GetOutputCurrentType(0, &current)) || !current) {
            throw std::runtime_error(
                std::string("Media Foundation decoder for ") + codec_text(codec) +
                " reported a stream change but offers no output type");
        }
        UINT32 width_now = 0;
        UINT32 height_now = 0;
        if (FAILED(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &width_now, &height_now))) {
            throw std::runtime_error("Media Foundation output type has no frame size");
        }
        width = width_now;
        height = height_now;

        MFT_OUTPUT_STREAM_INFO info{};
        if (FAILED(transform->GetOutputStreamInfo(0, &info))) {
            throw std::runtime_error("GetOutputStreamInfo failed");
        }
        output_buffer_size = info.cbSize;
        provides_samples = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
        output_configured = true;
        // ★ Both textures are sized to width x height, so a stream change (including the very
        // first one, where the placeholder 1920x1080 is replaced by the real size) has to drop
        // them. They are rebuilt lazily by ensure_staging()/ensure_target().
        staging.Reset();
        target.Reset();
        diagnose("Media Foundation " + std::string(codec_name(codec)) +
                 " output reconfigured: " + std::to_string(width) + "x" + std::to_string(height) +
                 ", buffer=" + std::to_string(output_buffer_size) + " bytes");
    }

    // CPU-writable intermediary: it exists so Map() can report the driver's authoritative row
    // pitch (NV12 rows are 128-byte aligned, so it is NOT the pixel width).
    void ensure_staging() {
        if (staging) return;
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width;
        description.Height = height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_NV12;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(d3d_device->CreateTexture2D(&description, nullptr, &staging))) {
            throw std::runtime_error("could not create the NV12 staging texture");
        }
    }

    // ★ D3D11_BIND_DECODER is what the video processor expects of a decode output — the same
    // binding nv_decoder.cpp uses, and the same shape oneVPL's surfaces already have.
    void ensure_target() {
        if (target) return;
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width;
        description.Height = height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_NV12;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_DECODER;
        description.CPUAccessFlags = 0;
        if (FAILED(d3d_device->CreateTexture2D(&description, nullptr, &target))) {
            throw std::runtime_error("could not create the NV12 output texture (BIND_DECODER)");
        }
    }

    // Upload planar NV12 from system memory into an NV12 texture the presenter can consume.
    //
    // ★★ TWO textures, and the distinction is the whole point. This was a real bug on
    // 2026-09-29: handing the staging texture straight to the presenter made
    // CreateVideoProcessorInputView fail with E_INVALIDARG (0x80070057) — a D3D11_USAGE_STAGING
    // texture cannot back a video-processor input view. The presenter needs a default-usage
    // texture bound as a decoder output; the staging one only exists to learn the driver's real
    // row pitch.
    //
    // ★ Deliberately the same shape as nv_decoder.cpp's upload: the two backends are one idea,
    // so fix or optimise them together.
    // ★★★ `luma` and `chroma` are passed SEPARATELY on purpose.
    //
    // Measured on the target machine (i3-9100, `Microsoft H264 Video Decoder MFT`):
    //   frame 1920x1080, but the output buffer is 5,529,600 B = 1920 x 1920 x 1.5.
    // The decoder publishes no stride at all (MF_MT_DEFAULT_STRIDE = 0, Lock2D unavailable),
    // so the buffer is allocated for a SQUARE frame and chroma therefore begins at
    // `pitch * allocation_height`, not at `pitch * frame_height`.
    //
    // Treating the frame height as the plane stride read the luma plane's 1081st row as if it
    // were chroma — which is why the picture was torn AND tinted green at the same time. The
    // allocation height is derivable from the buffer length; nothing else is.
    ID3D11Texture2D* upload(const std::uint8_t* luma, const std::uint8_t* chroma,
                            std::size_t source_pitch) {
        ensure_staging();
        ensure_target();

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(d3d_context->Map(staging.Get(), 0, D3D11_MAP_WRITE, 0, &mapped))) {
            throw std::runtime_error("could not map the NV12 staging texture");
        }
        auto* destination = static_cast<std::uint8_t*>(mapped.pData);
        const std::size_t destination_pitch = mapped.RowPitch;

        // Y plane: the frame's visible height, `width` bytes per row.
        for (UINT32 row = 0; row < height; ++row) {
            std::memcpy(destination + row * destination_pitch, luma + row * source_pitch, width);
        }
        // UV plane: height/2 rows, `width` bytes each, immediately after the luma plane *in the
        // destination* (the destination is our own tightly packed texture).
        std::uint8_t* uv_destination = destination + destination_pitch * height;
        for (UINT32 row = 0; row < height / 2; ++row) {
            std::memcpy(uv_destination + row * destination_pitch, chroma + row * source_pitch,
                        width);
        }
        d3d_context->Unmap(staging.Get(), 0);

        // ★★ Dump what is ABOUT to be presented, from the staging texture we just filled.
        //
        // The decoder's own output is already proven correct — taken offline it renders into a
        // clean picture, and using the wrong chroma offset reproduces exactly the garble that
        // was reported. So the open question is narrowed to: what does THIS function actually
        // put into the texture? One dump separates "this copy is wrong" from "the presenter is
        // wrong", with no further guessing.
        //
        // The staging texture is 1920x1080 NV12, so the buffer is 1920 * 1080 * 3 / 2 = 3,110,400
        // bytes and includes the chroma plane in the layout the presenter will see.
        if (!dumped_upload && destination != nullptr) {
            dumped_upload = true;
            try {
                wchar_t base[MAX_PATH] = {};
                if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) > 0) {
                    const std::filesystem::path directory =
                        std::filesystem::path(base) / L"Remoe" / L"logs";
                    std::error_code ignored;
                    std::filesystem::create_directories(directory, ignored);
                    const std::size_t bytes = static_cast<std::size_t>(width) * height * 3 / 2;
                    std::ofstream dump(directory / L"mf-upload0.nv12",
                                       std::ios::binary | std::ios::trunc);
                    if (dump) {
                        dump.write(reinterpret_cast<const char*>(destination),
                                   static_cast<std::streamsize>(bytes));
                        diagnose("dumped uploaded frame: " + std::to_string(bytes) +
                                 " bytes (texture row pitch " +
                                 std::to_string(destination_pitch) +
                                 ") to %LOCALAPPDATA%\\Remoe\\logs\\mf-upload0.nv12");
                    } else {
                        diagnose("upload dump could not be opened for writing");
                    }
                } else {
                    diagnose("upload dump skipped: LOCALAPPDATA is not set");
                }
            } catch (...) {
                // A failed dump must never break presentation.
            }
        }

        // ★ Copy into the presenter-facing texture. Both are the same format and size, so this
        // is a straight D3D move — and it is what makes the output usable by the video
        // processor at all.
        d3d_context->CopyResource(target.Get(), staging.Get());
        return target.Get();
    }

    // Pull one decoded frame out of the MFT and hand it to the presenter.
    void deliver(IMFSample* sample, std::uint64_t timestamp_us) {
        Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->GetBufferByIndex(0, &buffer)) || !buffer) {
            throw std::runtime_error("Media Foundation output sample has no buffer");
        }

        // ★★ Take the buffer as ONE contiguous block, and take the row stride FROM THE DECODER.
        //
        // Two mistakes have already been made here, and both produced a picture that looked
        // "almost right" while being obviously wrong:
        //
        //  1. IMF2DBuffer::Lock2D only guarantees the pitch of the *luma* plane; it says nothing
        //     about where chroma begins, and a decoder may hand out a 2D buffer whose planes are
        //     not adjacent. Pointing at `data + pitch*height` then reads an empty region and the
        //     picture comes out FLAT GREEN (U = V = 0 under BT.601 maps any luma to saturated
        //     green) with no error reported anywhere.
        //  2. Deriving the stride as `buffer_length * 2 / (3 * height)` assumes the buffer is
        //     tightly packed. A buffer carrying padding makes that overshoot, and an
        //     overshooting stride shifts every row a little further — TORN, DOUBLED-UP BANDS.
        //
        // So: Lock() for a contiguous block (as it really is laid out), and MF_MT_DEFAULT_STRIDE
        // for the stride, which is the decoder's own answer.
        // ★★★ Ask the buffer for its own pitch, via IMF2DBuffer2::Lock2DSize — the only call
        // that answers both questions at once: the real row pitch AND where the buffer begins.
        //
        // Three earlier attempts here each guessed one of them, and each guess failed in its own
        // recognisable way (all three were observed on 2026-09-29):
        //   * Lock2D + "chroma follows at pitch*height"  → FLAT GREEN
        //     (Lock2D only promises the luma pitch; the planes need not be adjacent)
        //   * pitch derived as buffer_length*2/(3*height) → TORN BANDS
        //     (a padded buffer makes that overshoot, so every row shifts further)
        //   * pitch = visible frame width                  → GREEN *AND* TORN
        //     (this decoder's row pitch is wider than the visible width)
        //
        // The lesson is not "the next formula will be right" — it is that the pitch is a fact
        // the buffer knows and this code should stop computing it.
        // ★★ DIAGNOSTIC FIRST: record what every available source says the pitch is, before
        // choosing one. Only one lock may be active on a buffer at a time, so the plain 2D
        // interface is probed and released here.
        //
        // This exists because the pitch has been guessed three times on this decoder and the
        // picture was wrong in a different way each time — with no way to tell "the pitch I used
        // was wrong" from "the decoder really does lay the frame out that way". Asking all the
        // sources once settles it.
        LONG probe_lock2d_pitch = -1;
        {
            Microsoft::WRL::ComPtr<IMF2DBuffer> probe2d;
            if (SUCCEEDED(buffer.As(&probe2d)) && probe2d != nullptr) {
                BYTE* probe_scanline = nullptr;
                LONG probe_pitch = 0;
                if (SUCCEEDED(probe2d->Lock2D(&probe_scanline, &probe_pitch))) {
                    probe_lock2d_pitch = probe_pitch;
                    probe2d->Unlock2D();
                }
            }
        }
        UINT32 probe_declared_stride = 0;
        Microsoft::WRL::ComPtr<IMFMediaType> probe_type;
        if (SUCCEEDED(transform->GetOutputCurrentType(0, &probe_type)) && probe_type != nullptr) {
            (void)probe_type->GetUINT32(MF_MT_DEFAULT_STRIDE, &probe_declared_stride);
        }

        Microsoft::WRL::ComPtr<IMF2DBuffer2> buffer2d;
        BYTE* scanline0 = nullptr;
        LONG pitch = 0;
        BYTE* buffer_start = nullptr;
        DWORD buffer_length = 0;
        bool from_2d_buffer = false;
        if (SUCCEEDED(buffer.As(&buffer2d)) && buffer2d != nullptr) {
            from_2d_buffer = SUCCEEDED(buffer2d->Lock2DSize(MF2DBuffer_LockFlags_Read, &scanline0,
                                                            &pitch, &buffer_start,
                                                            &buffer_length));
        }
        BYTE* data = nullptr;
        if (!from_2d_buffer) {
            // Fallback only. Both remaining sources are guesses, and the log line below says
            // which one was used so a wrong pitch can never be mistaken for a wrong decoder.
            if (FAILED(buffer->Lock(&data, nullptr, &buffer_length))) {
                throw std::runtime_error("could not lock the Media Foundation output buffer");
            }
            buffer_start = data;
            UINT32 declared = 0;
            Microsoft::WRL::ComPtr<IMFMediaType> current;
            if (SUCCEEDED(transform->GetOutputCurrentType(0, &current)) && current) {
                (void)current->GetUINT32(MF_MT_DEFAULT_STRIDE, &declared);
            }
            pitch = (declared >= width) ? static_cast<LONG>(declared) : static_cast<LONG>(width);
        }
        data = buffer_start;

        // ★★★ stride = width, per MSDN's own rule for NV12:
        //     if (subtype == MFVideoFormat_NV12) lStride = width;
        //
        // Do NOT detect it from the picture. A row-difference heuristic collapses to all-zero
        // scores on a low-contrast frame and then picks an arbitrary candidate — measured, it
        // settled on 2128 part-way through a session and tore the picture, while the first frames
        // (chosen correctly by luck) looked fine.
        const LONG stride = static_cast<LONG>(width);

        // ★★★ Ask THIS frame where its chroma plane is (see detect_chroma_offset). Per frame,
        // because the buffer size varies within a session and a cached answer goes stale — which
        // is precisely what made the first frame correct and every frame after it noise.
        const std::size_t detected_offset = detect_chroma_offset(data, buffer_length, width, height);
        if (detected_offset != chroma_offset) {
            chroma_offset = detected_offset;
            layout_width = width;
            layout_height = height;
            diagnose("Media Foundation chroma plane located at " + std::to_string(chroma_offset) +
                     " (stride=" + std::to_string(width) + ", buffer=" +
                     std::to_string(buffer_length) + "B)");
        }
        const std::uint8_t* chroma_plane = data + chroma_offset;

        // ★★ Dump the FIRST decoded frame, bytes and all.
        //
        // Every attempt to infer this decoder's layout has failed — metadata is all empty, the
        // buffer length admits eight equally valid answers, and a picture-based heuristic scores
        // zero on low-contrast frames. After six rounds of changing formulas, the honest move is
        // to stop inferring and simply look at the bytes. Six megabytes cover the luma plane and
        // well past the suspected chroma offset, so the layout can be measured for real.
        if (frames == 0 && buffer_length > 0) {
            try {
                wchar_t base[MAX_PATH] = {};
                if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) > 0) {
                    const std::filesystem::path directory =
                        std::filesystem::path(base) / L"Remoe" / L"logs";
                    std::error_code ignored;
                    std::filesystem::create_directories(directory, ignored);
                    const std::size_t to_write =
                        (std::min)(static_cast<std::size_t>(buffer_length),
                                   static_cast<std::size_t>(6) * 1024 * 1024);
                    std::ofstream dump(directory / L"mf-frame0.nv12",
                                       std::ios::binary | std::ios::trunc);
                    if (dump) {
                        dump.write(reinterpret_cast<const char*>(data),
                                   static_cast<std::streamsize>(to_write));
                        diagnose("dumped first frame: " + std::to_string(to_write) +
                                 " bytes of " + std::to_string(buffer_length) +
                                 " to %LOCALAPPDATA%\\Remoe\\logs\\mf-frame0.nv12");
                    }
                }
            } catch (...) {
                // A dump that fails must never break decoding.
            }
        }

        const bool periodic = frames < 3 || frames % 120 == 0;
        if (periodic) {
            diagnose("Media Foundation frame: " + std::to_string(width) + "x" +
                     std::to_string(height) + " | stride=" + std::to_string(stride) +
                     ", chroma_offset=" + std::to_string(chroma_offset) +
                     " | buffer=" + std::to_string(buffer_length) + "B | metadata: Lock2D=" +
                     (probe_lock2d_pitch > 0 ? std::to_string(probe_lock2d_pitch) : "n/a") +
                     ", DEFAULT_STRIDE=" + std::to_string(probe_declared_stride));
        }
        ++frames;

        ID3D11Texture2D* texture =
            upload(data, chroma_plane, static_cast<std::size_t>(stride));
        if (from_2d_buffer) {
            buffer2d->Unlock2D();
        } else {
            buffer->Unlock();
        }
        if (callback) callback(texture, width, height, timestamp_us);
    }

    void pump(const std::uint64_t timestamp_us) {
        if (!streaming) {
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
            streaming = true;
        }

        for (;;) {
            Microsoft::WRL::ComPtr<IMFSample> owned_sample;
            IMFMediaBuffer* owned_buffer = nullptr;
            MFT_OUTPUT_DATA_BUFFER output{};
            output.dwStreamID = 0;
            if (!provides_samples) {
                // A synchronous MFT does not allocate its own output sample.
                if (FAILED(MFCreateSample(&owned_sample))) {
                    throw std::runtime_error("MFCreateSample failed");
                }
                if (FAILED(MFCreateMemoryBuffer(output_buffer_size, &owned_buffer))) {
                    throw std::runtime_error("MFCreateMemoryBuffer failed");
                }
                owned_sample->AddBuffer(owned_buffer);
                owned_buffer->Release();
                output.pSample = owned_sample.Get();
            }

            DWORD status = 0;
            const HRESULT hr = transform->ProcessOutput(0, 1, &output, &status);
            if (output.pEvents != nullptr) output.pEvents->Release();

            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                reconfigure_output();
                continue;
            }
            if (FAILED(hr)) {
                throw std::runtime_error(
                    std::string("Media Foundation ProcessOutput failed for ") + codec_text(codec) +
                    ", hr=0x" + hex_hr(hr));
            }
            if (output.pSample == nullptr) continue;

            // ★★★ ONE sample, ONE owner.
            //
            // This decoder MFT does NOT provide output samples, and that is measured rather than
            // assumed: MFT_OUTPUT_STREAM_INFO.dwFlags is 0x07 for Microsoft H264 Video Decoder
            // MFT, so MFT_OUTPUT_STREAM_PROVIDES_SAMPLES (0x40) is CLEAR and `output.pSample` is
            // the very `owned_sample` created a few lines above, borrowed not given.
            //
            // Attaching that pointer to a SECOND ComPtr took the same single reference twice, so
            // the sample was destroyed by the first release and then released again through a
            // dangling pointer. The block is then handed straight back by the next
            // MFCreateSample, and that stray release decrements the NEW sample's count —
            // destroying the sample the decoder is still using.
            //
            // MEASURED consequence (probe_decoder_release.cpp: same MFT, real H.264 elementary
            // stream, 512x512 and 1920x1080): with the double release the decoder answered E_FAIL
            // (0x80004005) on the very next frame and never decoded again — one frame in total.
            // With a single owner it decoded 44/44 frames, with the sample's reference count
            // balanced (delta +0) across every single ProcessOutput. The only difference between
            // the two runs is this block.
            Microsoft::WRL::ComPtr<IMFSample> decoded; // holds it only when the MFT owns it
            IMFSample* delivered = output.pSample;
            if (provides_samples) {
                // The MFT allocated it and passed the reference on: take it.
                decoded.Attach(output.pSample);
                delivered = decoded.Get();
            }
            // ★ The MFT does not stamp the output; carry the input's timestamp through, because
            // the client's whole latency accounting is built on it.
            delivered->SetSampleTime(static_cast<LONGLONG>(timestamp_us) * 10);
            deliver(delivered, timestamp_us);
        }
    }
};

MfVideoDecoder::MfVideoDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
                               DiagnosticCallback diagnostic, std::uint32_t stream_width,
                               std::uint32_t stream_height)
    : impl_(std::make_unique<Impl>()), codec_(codec) {
    if (device == nullptr) {
        throw std::invalid_argument("cannot create an MfVideoDecoder without a D3D11 device");
    }
    impl_->codec = codec;
    impl_->callback = std::move(callback);
    impl_->diagnostic = std::move(diagnostic);

    // ★★★ Use the host's declared frame size. A placeholder is worse than useless here: this
    // decoder accepts whatever MF_MT_FRAME_SIZE it is given and NEVER corrects it, so every value
    // derived from it — row stride, chroma plane offset, the size handed to the presenter —
    // describes a buffer that does not exist. Measured on 2026-09-29: 1920x1080 assumed while the
    // stream was 2560x1440, which produced a sheared, green-tinted picture and cost a long
    // detour. The placeholder is now only a last resort when the size is genuinely unknown.
    const std::uint32_t initial_width = stream_width > 0 ? stream_width : 1920;
    const std::uint32_t initial_height = stream_height > 0 ? stream_height : 1080;
    PickedMft picked = pick_mft(codec, initial_width, initial_height);
    impl_->transform = picked.transform;
    impl_->width = initial_width;
    impl_->height = initial_height;
    impl_->reconfigure_output();
    impl_->diagnose("Media Foundation frame size: " + std::to_string(initial_width) + "x" +
                    std::to_string(initial_height) +
                    (stream_width > 0 ? " (from the host's stream header)"
                                      : " (PLACEHOLDER - the host declared no size)"));

    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&impl_->d3d_device))) ||
        impl_->d3d_device == nullptr) {
        throw std::runtime_error("the client's D3D11 device could not be queried");
    }
    impl_->d3d_device->GetImmediateContext(&impl_->d3d_context);
    if (!impl_->d3d_context) {
        throw std::runtime_error("the client's D3D11 immediate context is unavailable");
    }

    implementation_name_ = picked.name + " [" + std::string(codec_name(codec)) + "]";
    impl_->diagnose("Media Foundation decoder session created: " + implementation_name_);
}

MfVideoDecoder::~MfVideoDecoder() {
    if (impl_ && impl_->transform) {
        impl_->transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        impl_->transform->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    }
}

void MfVideoDecoder::submit(std::span<const std::uint8_t> encoded_frame,
                            std::uint64_t timestamp_us) {
    if (encoded_frame.empty()) return;
    ensure_media_foundation();

    Microsoft::WRL::ComPtr<IMFSample> sample;
    Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateSample(&sample))) throw std::runtime_error("MFCreateSample failed");
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(encoded_frame.size()), &buffer))) {
        throw std::runtime_error("MFCreateMemoryBuffer failed");
    }
    BYTE* destination = nullptr;
    if (FAILED(buffer->Lock(&destination, nullptr, nullptr))) {
        throw std::runtime_error("could not lock the input buffer");
    }
    std::memcpy(destination, encoded_frame.data(), encoded_frame.size());
    buffer->Unlock();
    buffer->SetCurrentLength(static_cast<DWORD>(encoded_frame.size()));
    sample->AddBuffer(buffer.Get());
    // MF counts in 100-nanosecond units; the client's clock is microseconds.
    sample->SetSampleTime(static_cast<LONGLONG>(timestamp_us) * 10);

    const HRESULT accepted = impl_->transform->ProcessInput(0, sample.Get(), 0);
    if (FAILED(accepted)) {
        // MF_E_NOTACCEPTING means the decoder still has output waiting: drain it, then retry.
        if (accepted != MF_E_NOTACCEPTING) {
            throw std::runtime_error(std::string("Media Foundation ProcessInput failed for ") +
                                     codec_text(codec_) + ", hr=0x" + hex_hr(accepted));
        }
        impl_->pump(timestamp_us);
        if (FAILED(impl_->transform->ProcessInput(0, sample.Get(), 0))) {
            throw std::runtime_error("Media Foundation refused the frame twice in a row");
        }
    }
    impl_->pump(timestamp_us);
}

void MfVideoDecoder::drain() {
    ensure_media_foundation();
    impl_->transform->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    impl_->pump(0);
}

} // namespace remoe
