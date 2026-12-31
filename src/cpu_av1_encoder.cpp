#include "cpu_av1_encoder.h"

#include "video_encoder.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace remoe {

// `create_nvenc_encoder` is provided by nvenc_encoder.cpp (declared in video_encoder.h rather than
// in a private header, so the shared interface stays in one place).

namespace {

void check_hr(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::string(operation) + " failed, HRESULT=0x" +
                                 [](HRESULT value) {
                                     char text[16]{};
                                     sprintf_s(text, "%08lX",
                                               static_cast<unsigned long>(value));
                                     return std::string(text);
                                 }(hr));
    }
}

// Prefers the NVIDIA adapter so NVENC is guaranteed to be available. Falls back
// to the default hardware device when no NVIDIA adapter is enumerated.
Microsoft::WRL::ComPtr<ID3D11Device> create_encoder_device(
    Microsoft::WRL::ComPtr<ID3D11DeviceContext>& context) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

    Microsoft::WRL::ComPtr<IDXGIAdapter1> selected;
    for (UINT index = 0;; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description))) continue;
        if (description.VendorId == 0x10DE) {  // NVIDIA
            selected = adapter;
            break;
        }
    }

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    D3D_FEATURE_LEVEL level{};
    check_hr(D3D11CreateDevice(
                 selected.Get(),
                 selected ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                 nullptr,
                 D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                 nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context),
             "D3D11CreateDevice(NVENC)");
    return device;
}

class CpuNvencEncoder final : public CpuVideoEncoder {
public:
    CpuNvencEncoder(VideoCodec codec, std::uint32_t width, std::uint32_t height,
                    std::uint32_t fps, std::uint32_t bitrate_bps,
                    protocol::VideoRateControl rate_control, std::uint32_t quality)
        : codec_(codec),
          // Same shape as the AV1-only string that shipped before, so the GDI startup log stays
          // byte-identical for the codec we already ship.
          name_("NVIDIA NVENC hardware " + std::string(codec_name(codec)) + " (GDI upload)") {
        // Build the device and encoder in the constructor body. Doing it in the
        // member-init list would use context_ before its declaration order
        // guarantees construction, which is undefined behaviour.
        device_ = create_encoder_device(context_);
        std::cerr << "[gdi] NVENC D3D11 device ready\n" << std::flush;
        inner_ = create_nvenc_encoder(codec_, device_.Get(), width, height, fps,
                                      bitrate_bps, rate_control, quality);
        std::cerr << "[gdi] NVENC " << codec_name(codec_) << " encoder ready\n" << std::flush;
    }

    std::vector<EncodedVideoFrame> encode(std::span<const std::uint8_t> bgra,
                                          std::uint32_t source_width,
                                          std::uint32_t source_height,
                                          std::uint32_t source_stride,
                                          bool force_key_frame) override {
        ID3D11Texture2D* target = inner_->input_texture();
        if (!target) throw std::runtime_error("NVENC input texture unavailable");

        D3D11_TEXTURE2D_DESC target_description{};
        target->GetDesc(&target_description);
        ensure_staging(target_description);
        upload(bgra, source_width, source_height, source_stride, target_description);
        context_->CopyResource(target, staging_.Get());
        return inner_->encode(force_key_frame);
    }

    std::vector<EncodedVideoFrame> drain() override { return inner_->drain(); }

    bool reconfigure_bitrate(std::uint32_t bitrate_bps) override {
        return inner_->reconfigure_bitrate(bitrate_bps);
    }

    VideoCodec codec() const noexcept override { return codec_; }

    std::string_view name() const noexcept override { return name_; }

private:
    void ensure_staging(const D3D11_TEXTURE2D_DESC& target_description) {
        if (staging_ && staging_width_ == target_description.Width &&
            staging_height_ == target_description.Height &&
            staging_format_ == target_description.Format) {
            return;
        }
        D3D11_TEXTURE2D_DESC description = target_description;
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        description.MiscFlags = 0;
        staging_.Reset();
        check_hr(device_->CreateTexture2D(&description, nullptr, &staging_),
                 "CreateTexture2D(upload staging)");
        staging_width_ = target_description.Width;
        staging_height_ = target_description.Height;
        staging_format_ = target_description.Format;
    }

    void upload(std::span<const std::uint8_t> bgra, std::uint32_t source_width,
                std::uint32_t source_height, std::uint32_t source_stride,
                const D3D11_TEXTURE2D_DESC& target_description) {
        const std::uint8_t* source = bgra.data();
        if (!source) throw std::runtime_error("null BGRA frame for NVENC upload");

        D3D11_MAPPED_SUBRESOURCE mapped{};
        check_hr(context_->Map(staging_.Get(), 0, D3D11_MAP_WRITE, 0, &mapped),
                 "Map(upload staging)");

        // NVENC's ARGB input buffer and GDI's 32-bit DIB share the BGRA byte
        // order, so the rows can be copied verbatim. Clamp to whichever surface
        // is smaller so a dimension mismatch degrades to a partial frame rather
        // than an out-of-bounds read.
        const std::uint32_t rows = (std::min)(source_height, target_description.Height);
        const std::uint32_t source_bytes =
            (std::min)(source_stride, source_width * 4u);
        const std::uint32_t copy_bytes =
            (std::min)(source_bytes, static_cast<std::uint32_t>(mapped.RowPitch));
        for (std::uint32_t row = 0; row < rows; ++row) {
            std::memcpy(static_cast<std::uint8_t*>(mapped.pData) +
                            static_cast<std::size_t>(row) * mapped.RowPitch,
                        source + static_cast<std::size_t>(row) * source_stride,
                        copy_bytes);
        }
        context_->Unmap(staging_.Get(), 0);
    }

    VideoCodec codec_;
    std::string name_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    std::unique_ptr<VideoEncoder> inner_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
    UINT staging_width_ = 0;
    UINT staging_height_ = 0;
    DXGI_FORMAT staging_format_ = DXGI_FORMAT_UNKNOWN;
};

} // namespace

std::unique_ptr<CpuVideoEncoder> create_nvenc_cpu_encoder(
    VideoCodec codec, std::uint32_t width, std::uint32_t height, std::uint32_t fps,
    std::uint32_t bitrate_bps, protocol::VideoRateControl rate_control,
    std::uint32_t quality) {
    return std::make_unique<CpuNvencEncoder>(codec, width, height, fps, bitrate_bps,
                                             rate_control, quality);
}

// ── The codec-aware CPU factory ──────────────────────────────────────────────────────────────────
// Defined **here** rather than in video_encoder.cpp on purpose: only this target compiles this
// translation unit (see the note in video_encoder.cpp), so this is the one and only place the
// GDI/software path's encoders can be selected from.
std::unique_ptr<CpuVideoEncoder> create_cpu_video_encoder(
    VideoCodec codec, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    // NVENC is the only back end reachable from this path (see cpu_av1_encoder.h). When step 3 adds
    // Intel oneVPL, its sources have to be added to the GDI target as well, not just to the DD one.
    return create_nvenc_cpu_encoder(codec, width, height, fps, bitrate_bps, rate_control, quality);
}

std::vector<HostEncoderSupport> probe_cpu_host_encoders() {
    // Cached for the process: which encoders a GPU offers does not change while the host runs, and
    // every new session would otherwise pay for a fresh round of device and encoder creation.
    static const std::vector<HostEncoderSupport> cached = [] {
        std::vector<HostEncoderSupport> support;
        support.reserve(3);
        std::cout << "encoder capability probe (CPU-surface path):\n";
        for (const VideoCodec codec : {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264}) {
            HostEncoderSupport entry;
            entry.codec = codec;
            try {
                auto encoder = create_nvenc_cpu_encoder(codec, 640, 360, 30, 2'000'000,
                                                        protocol::VideoRateControl::Cbr, 28);
                std::cout << "  NVENC " << codec_name(codec) << ": available (" << encoder->name()
                          << ")\n";
                entry.nvenc = true;
            } catch (const std::exception& error) {
                std::cout << "  NVENC " << codec_name(codec) << ": unavailable — " << error.what()
                          << '\n';
            }
            support.push_back(entry);
        }
        return support;
    }();
    return cached;
}

} // namespace remoe
