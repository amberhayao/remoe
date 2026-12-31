#include "nv_decoder.h"

#include <stdexcept>
#include <utility>

#if defined(REMOE_HAS_NVDECODER)

#include <Windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <cuda.h>

#include "NvDecoder/NvDecoder.h"

// ★ NvCodecUtils.h (pulled in by NvDecoder.h) references a global `logger` that the SDK
// deliberately leaves for the application to define — every sample defines it in its own
// main (e.g. AppEncD3D12.cpp). Without a definition the link fails with an unresolved
// `?logger@@3PEAVLogger@simplelogger@@EA`, because NvDecoder.cpp instantiates check().
//
// ★ It must be at GLOBAL scope, exactly like Logger.h:255 (`extern simplelogger::Logger
// *logger;` sits after the closing brace of the namespace). Putting it inside namespace
// simplelogger gives a different mangled name (`?logger@simplelogger@@...`) and the linker
// still reports the same unresolved symbol — declaration and definition must agree on scope.
//
// A null logger is safe: LogTransaction checks for null and falls back to std::cout. This
// client does its own logging (diagnostic_log) anyway, and a GUI process has no console.
simplelogger::Logger* logger = nullptr;

// ★★ REMOVED (2026-09-29): the delay-load failure hook `__pfnDliFailureHook2` that used to sit
// here. It converted a failed nvcuda.dll/nvcuvid.dll load into a C++ exception — and that does
// NOT work.
//
// `__delayLoadHelper2` wraps the load in its own `__try/__except`, so a C++ exception thrown
// from the hook is claimed by THAT SEH handler first; the helper then re-raises SEH, which
// `catch (const std::exception&)` misses under /EHsc. On an Intel-only machine the observed
// result was the client **starting and immediately vanishing** (the launcher probes decoders
// during WM_CREATE, so the unhandled exception took the window with it), rather than the
// fallback chain stepping over to oneVPL.
//
// Replacement: `nvidia_driver_libraries_loadable()` above — an explicit LoadLibraryW check
// made BEFORE the first CUDA call, which never enters the delay-load failure path at all.
//
// ★ Keep /DELAYLOAD in CMakeLists.txt: that part is what stops the exe from demanding
// nvcuda.dll AT LOAD TIME on a machine without the NVIDIA driver. Only the hook is gone.

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#endif // REMOE_HAS_NVDECODER

namespace remoe {

#if defined(REMOE_HAS_NVDECODER)
namespace {

// ★ switch over every enumerator, no `default`: adding a codec has to be a compile-time
// error here, not a silent wrong codec at runtime. (The H265 black screen was exactly this
// class of mistake made the other way round.)
cudaVideoCodec nv_video_codec(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::Av1: return cudaVideoCodec_AV1;
    case VideoCodec::H265: return cudaVideoCodec_HEVC;
    case VideoCodec::H264: return cudaVideoCodec_H264;
    }
    throw std::invalid_argument("codec has no NVDEC mapping");
}

std::string cuda_error_text(CUresult result) {
    const char* name = nullptr;
    const char* description = nullptr;
    if (cuGetErrorName(result, &name) != CUDA_SUCCESS || name == nullptr) {
        name = "CUDA_ERROR_UNKNOWN";
    }
    if (cuGetErrorString(result, &description) != CUDA_SUCCESS || description == nullptr) {
        description = "";
    }
    return std::string(name) + " (" + std::to_string(static_cast<int>(result)) + ") " + description;
}

// ★★ Load the NVIDIA driver libraries EXPLICITLY before any CUDA entry point is touched.
//
// These two DLLs are delay-loaded (CMakeLists.txt, /DELAYLOAD) so the exe can start on a
// machine without the NVIDIA driver. That solves the load-time problem — but it makes the
// FIRST CUDA CALL the moment they get resolved, and `cuInit` in the constructor below is
// exactly that moment. When the load fails there, the delay-load machinery raises a **SEH**
// exception, and the failure-hook trick (converting it to a C++ exception) does NOT work:
// `__delayLoadHelper2` wraps the load in its own `__try/__except`, so a C++ exception thrown
// from the hook is claimed by THAT SEH handler first, after which the helper re-raises SEH —
// and `catch (const std::exception&)` in create_video_decoder() cannot catch SEH under /EHsc.
//
// Observed 2026-09-29 on an Intel-only machine (i3-9100, no NVIDIA driver): the client
// **started and immediately vanished**. The launcher probes decoders while handling WM_CREATE
// (to annotate the codec picker), so the unhandled exception took the window down with it —
// instead of the fallback chain quietly stepping over to oneVPL.
//
// LoadLibraryW is the deterministic answer: it returns NULL, raises nothing, and lets this
// constructor throw an ordinary std::runtime_error that create_video_decoder() does catch.
// ★ The modules are intentionally NOT freed: they must stay loaded for the whole session.
bool nvidia_driver_libraries_loadable(std::string& missing_name) {
    for (const wchar_t* name : {L"nvcuda.dll", L"nvcuvid.dll"}) {
        if (LoadLibraryW(name) != nullptr) continue;
        missing_name.clear();
        const int size = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
        if (size > 1) {
            missing_name.resize(static_cast<std::size_t>(size - 1));
            WideCharToMultiByte(CP_UTF8, 0, name, -1, missing_name.data(), size, nullptr, nullptr);
        }
        return false;
    }
    return true;
}

} // namespace

struct NvDecoderAdapter::Impl {
    CUcontext context = nullptr;
    std::unique_ptr<NvDecoder> decoder;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d_context;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    std::uint32_t texture_width = 0;
    std::uint32_t texture_height = 0;
    DXGI_FORMAT texture_format = DXGI_FORMAT_NV12;
    FrameCallback callback;
    DiagnosticCallback diagnostic;
    std::uint64_t frames = 0;

    ~Impl() {
        texture.Reset();
        d3d_context.Reset();
        d3d_device.Reset();
        decoder.reset();
        if (context != nullptr) {
            // The context is thread-affine; make it current again before destroying it so a
            // destroy from a different thread than the create cannot fail silently.
            cuCtxSetCurrent(context);
            cuCtxDestroy(context);
            context = nullptr;
        }
    }

    void diagnose(std::string message) const noexcept {
        if (!diagnostic) return;
        try {
            diagnostic(std::move(message));
        } catch (...) {
        }
    }

    void ensure_texture(std::uint32_t width, std::uint32_t height, DXGI_FORMAT format) {
        if (texture && texture_width == width && texture_height == height &&
            texture_format == format) {
            return;
        }
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width;
        description.Height = height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = format;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        // D3D11_BIND_DECODER is what the video processor expects of a decode output; it is
        // also what the oneVPL backend's surfaces are, so the presenter sees one shape.
        description.BindFlags = D3D11_BIND_DECODER;
        description.CPUAccessFlags = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> created;
        const HRESULT result = d3d_device->CreateTexture2D(&description, nullptr, &created);
        if (FAILED(result)) {
            throw std::runtime_error("could not create the NV12 texture for the NvDecoder output, "
                                     "HRESULT " + std::to_string(result));
        }
        texture = std::move(created);
        texture_width = width;
        texture_height = height;
        texture_format = format;
    }

    // A staging copy of the same format, used once to read back what actually landed in the
    // decode texture (and to learn the row pitch the driver really uses).
    bool ensure_staging(std::uint32_t width, std::uint32_t height, DXGI_FORMAT format) {
        if (staging) return true;
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width;
        description.Height = height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = format;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        const HRESULT result = d3d_device->CreateTexture2D(&description, nullptr, &staging);
        return SUCCEEDED(result) && staging != nullptr;
    }

    void present(std::uint8_t* frame, std::int64_t timestamp_us) {
        const auto width = static_cast<std::uint32_t>(decoder->GetWidth());
        const auto luma_height = static_cast<std::uint32_t>(decoder->GetHeight());
        const auto chroma_height = static_cast<std::uint32_t>(decoder->GetChromaHeight());
        // ★★ The decoder output format is NOT ours to choose — NvDecoder derives it from the
        // bitstream, and GetOutputFormat()/GetBPP() are read-only. A 10-bit source (exactly
        // what an HDR desktop can produce upstream) decodes into P010, where every sample is
        // TWO bytes. Sizing the rows as if it were NV12 halves the stride and shears the
        // picture into vertical combs, with no error anywhere. So every size comes from GetBPP().
        const std::uint32_t bytes_per_sample = static_cast<std::uint32_t>(decoder->GetBPP());
        const cudaVideoSurfaceFormat surface_format = decoder->GetOutputFormat();
        const DXGI_FORMAT texture_pixel_format =
            bytes_per_sample >= 2 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        ensure_texture(width, luma_height, texture_pixel_format);

        // ★ NvDecoder's host-memory layout is tight: NvDecoder.cpp keeps m_nDeviceFramePitch
        // at 0 for host frames and copies out with dstPitch = GetWidth() * BPP. So the luma
        // plane is width*luma_height bytes and the interleaved UV plane follows it directly.
        const std::size_t luma_row_bytes =
            static_cast<std::size_t>(width) * bytes_per_sample;
        const auto* luma = frame;
        const auto* chroma = frame + luma_row_bytes * luma_height;

        // ★★ The driver's NV12 row pitch is NOT the pixel width. Measured on this machine:
        // width 3440 → texture pitch **3456** (128-byte aligned), and UpdateSubresource reads
        // the SOURCE with that same pitch. Feeding it a tightly packed buffer therefore shifts
        // every row by 16 bytes → vertical combing that survived three different upload APIs,
        // none of which reported an error, because the data layout was the problem all along.
        //
        // The path that cannot be wrong: write through a staging texture (Map reports the pitch
        // the driver actually wants), then CopyResource — same format and size, so D3D moves
        // both planes itself.
        if (ensure_staging(width, luma_height, texture_pixel_format)) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(d3d_context->Map(staging.Get(), 0, D3D11_MAP_WRITE, 0, &mapped))) {
                auto* destination = static_cast<std::uint8_t*>(mapped.pData);
                const std::size_t driver_pitch = mapped.RowPitch;
                for (std::uint32_t row = 0; row < luma_height; ++row) {
                    std::memcpy(destination + static_cast<std::size_t>(row) * driver_pitch,
                                luma + static_cast<std::size_t>(row) * luma_row_bytes,
                                luma_row_bytes);
                }
                // Chroma follows the luma plane immediately on both sides.
                auto* destination_chroma = destination + driver_pitch * luma_height;
                for (std::uint32_t row = 0; row < chroma_height; ++row) {
                    std::memcpy(destination_chroma + static_cast<std::size_t>(row) * driver_pitch,
                                chroma + static_cast<std::size_t>(row) * luma_row_bytes,
                                luma_row_bytes);
                }
                d3d_context->Unmap(staging.Get(), 0);
                d3d_context->CopyResource(texture.Get(), staging.Get());
                if (frames == 0) {
                    diagnose("NvDecoder upload: driver_row_pitch=" +
                             std::to_string(driver_pitch) + ", source_row_bytes=" +
                             std::to_string(luma_row_bytes));
                }
            }
        }

        const bool periodic = frames < 3 || frames % 120 == 0;
        ++frames;
        if (periodic) {
            // Separates "the upload dropped the chroma plane" from "the decoded chroma really
            // is zero". Identical picture on screen, completely different fixes.
            const std::size_t chroma_bytes = luma_row_bytes * chroma_height;
            std::size_t chroma_nonzero = 0;
            for (std::size_t index = 0; index < chroma_bytes; ++index) {
                if (chroma[index] != 0) {
                    chroma_nonzero = index + 1;
                    break;
                }
            }
            diagnose("NvDecoder frame ready: " + std::to_string(width) + "x" +
                     std::to_string(luma_height) + ", surface=" +
                     std::to_string(static_cast<int>(surface_format)) + ", bpp=" +
                     std::to_string(bytes_per_sample) + ", row_bytes=" +
                     std::to_string(luma_row_bytes) + ", chroma_first_nonzero=" +
                     std::to_string(chroma_nonzero) + "/" + std::to_string(chroma_bytes) +
                     ", timestamp_us=" + std::to_string(timestamp_us));

            // (The upload path reports the driver's real row pitch on the first frame; that is
            // the number that matters for stride bugs, so no separate read-back is needed.)
        }
        if (callback) {
            callback(texture.Get(), width, luma_height,
                     static_cast<std::uint64_t>(timestamp_us));
        }
    }
};

#else

struct NvDecoderAdapter::Impl {};

#endif // REMOE_HAS_NVDECODER

bool NvDecoderAdapter::compiled_in() noexcept {
#if defined(REMOE_HAS_NVDECODER)
    return true;
#else
    return false;
#endif
}

NvDecoderAdapter::NvDecoderAdapter(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
                                   DiagnosticCallback diagnostic)
    : impl_(std::make_unique<Impl>()), codec_(codec) {
#if defined(REMOE_HAS_NVDECODER)
    if (device == nullptr) {
        throw std::invalid_argument("cannot create an NvDecoder without a D3D11 device");
    }
    // ★★ Check the driver libraries are actually loadable BEFORE the first CUDA call, and fail
    // with an ordinary std::runtime_error. That is what lets create_video_decoder() quietly
    // step over this backend. Leaving it to the delay-load failure path is exactly what made
    // the client start and vanish on an Intel-only machine — see the note above
    // nvidia_driver_libraries_loadable().
    {
        std::string missing;
        if (!nvidia_driver_libraries_loadable(missing)) {
            throw std::runtime_error(
                (missing.empty() ? std::string("the NVIDIA driver library") : missing) +
                " could not be loaded — install the NVIDIA driver to use the NvDecoder backend");
        }
    }
    impl_->callback = std::move(callback);
    impl_->diagnostic = std::move(diagnostic);

    // cuInit/cuDeviceGet/cuCtxCreate are the smallest amount of CUDA needed to hand a
    // context to NvDecoder. No interop, no D3D11 registration — see the header.
    CUresult status = cuInit(0);
    if (status != CUDA_SUCCESS) {
        throw std::runtime_error("cuInit failed: " + cuda_error_text(status));
    }
    CUdevice cuda_device = 0;
    status = cuDeviceGet(&cuda_device, 0);
    if (status != CUDA_SUCCESS) {
        throw std::runtime_error("cuDeviceGet failed: " + cuda_error_text(status));
    }
    status = cuCtxCreate(&impl_->context, 0, cuda_device);
    if (status != CUDA_SUCCESS) {
        throw std::runtime_error("cuCtxCreate failed: " + cuda_error_text(status));
    }

    char device_name[128] = {};
    cuDeviceGetName(device_name, sizeof(device_name), cuda_device);

    // bLowLatency trims the decoder's surface pool, which is what a remote desktop wants.
    // ★ If AV1 decoding misbehaves, this flag is the first thing to try turning off.
    impl_->decoder = std::make_unique<NvDecoder>(impl_->context, /*bUseDeviceFrame=*/false,
                                                 nv_video_codec(codec),
                                                 /*bLowLatency=*/true);

    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&impl_->d3d_device))) ||
        impl_->d3d_device == nullptr) {
        throw std::runtime_error("the client's D3D11 device could not be queried for NvDecoder output");
    }
    impl_->d3d_device->GetImmediateContext(&impl_->d3d_context);
    if (impl_->d3d_context == nullptr) {
        throw std::runtime_error("the client's D3D11 immediate context is unavailable");
    }
    // (No D3D11.1 context needed. WriteToSubresource/ReadFromSubresource do not exist in the
    // Windows SDK's d3d11_1.h — that was checked against the installed SDK, not assumed.
    // Plane access goes through UpdateSubresource with ONE D3D11_SUBRESOURCE_DATA covering
    // the whole subresource; see present().)

    const std::string device_text = device_name[0] ? device_name : "unknown device";
    implementation_name_ = "NVIDIA NvDecoder " + std::string(codec_name(codec)) +
                           " (NVDEC, host memory, " + device_text + ")";
    impl_->diagnose("NvDecoder session created: " + implementation_name_);
#else
    (void)device;
    (void)callback;
    (void)diagnostic;
    throw std::runtime_error(
        "the NVIDIA NvDecoder backend was not compiled in (no CUDA toolkit was found when "
        "this client was configured)");
#endif
}

NvDecoderAdapter::~NvDecoderAdapter() = default;

void NvDecoderAdapter::submit(std::span<const std::uint8_t> encoded_frame,
                             std::uint64_t timestamp_us) {
#if defined(REMOE_HAS_NVDECODER)
    if (encoded_frame.empty() || !impl_ || !impl_->decoder) return;
    const int decoded = impl_->decoder->Decode(encoded_frame.data(),
                                               static_cast<int>(encoded_frame.size()), 0,
                                               static_cast<std::int64_t>(timestamp_us));
    // Every frame NvDecoder reports as available must be drained before the next Decode.
    for (int index = 0; index < decoded; ++index) {
        std::int64_t frame_timestamp = 0;
        std::uint8_t* frame = impl_->decoder->GetFrame(&frame_timestamp);
        if (frame == nullptr) break;
        impl_->present(frame, frame_timestamp);
    }
#else
    (void)encoded_frame;
    (void)timestamp_us;
#endif
}

void NvDecoderAdapter::drain() {
#if defined(REMOE_HAS_NVDECODER)
    if (!impl_ || !impl_->decoder) return;
    const int flushed = impl_->decoder->Decode(nullptr, 0, CUVID_PKT_ENDOFSTREAM, 0);
    for (int index = 0; index < flushed; ++index) {
        std::int64_t frame_timestamp = 0;
        std::uint8_t* frame = impl_->decoder->GetFrame(&frame_timestamp);
        if (frame == nullptr) break;
        impl_->present(frame, frame_timestamp);
    }
#endif
}

} // namespace remoe
