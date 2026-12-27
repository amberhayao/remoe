#include "cpu_av1_encoder.h"

#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstring>
#include <stdexcept>
#include <string>

namespace remoe {
namespace {

using Microsoft::WRL::ComPtr;

void check_hr(HRESULT status, const char* operation) {
    if (FAILED(status)) {
        throw std::runtime_error(std::string(operation) + " failed, HRESULT=" + std::to_string(status));
    }
}

class CpuNvencEncoder final : public CpuVideoEncoder {
public:
    CpuNvencEncoder(IDXGIAdapter* adapter, VideoCodec codec, std::uint32_t width, std::uint32_t height,
                    std::uint32_t fps, std::uint32_t bitrate_bps,
                    protocol::VideoRateControl rate_control, std::uint32_t quality)
        : width_(width), height_(height) {
        check_hr(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                     D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                     nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, &context_),
                 "D3D11CreateDevice(NVENC)");
        encoder_ = create_nvenc_encoder(codec, device_.Get(), width, height, fps, bitrate_bps, rate_control, quality);

        D3D11_TEXTURE2D_DESC description{};
        encoder_->input_texture()->GetDesc(&description);
        encoder_->discard_input();
        if (description.Width != width || description.Height != height ||
            description.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
            throw std::runtime_error("unexpected NVENC BGRA input texture");
        }
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        description.MiscFlags = 0;
        check_hr(device_->CreateTexture2D(&description, nullptr, &staging_), "CreateTexture2D(GDI upload)");
    }

    std::vector<EncodedVideoFrame> encode(std::span<const std::uint8_t> bgra,
        std::uint32_t width, std::uint32_t height, std::uint32_t stride, bool force_key_frame) override {
        const auto row_bytes = static_cast<std::size_t>(width_) * 4;
        if (width < width_ || height < height_ || stride / 4 < width ||
            static_cast<std::uint64_t>(stride) * (height_ - 1) + row_bytes > bgra.size()) {
            throw std::runtime_error("GDI frame is smaller than the encoder input");
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        check_hr(context_->Map(staging_.Get(), 0, D3D11_MAP_WRITE, 0, &mapped), "Map(GDI upload)");
        // The top-down GDI DIB and the NVENC ARGB texture have the same byte order.
        // Copy only the encoded area (the source can have an odd last row or column).
        for (std::uint32_t row = 0; row < height_; ++row) {
            std::memcpy(static_cast<std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch,
                        bgra.data() + static_cast<std::size_t>(row) * stride, row_bytes);
        }
        context_->Unmap(staging_.Get(), 0);
        context_->CopyResource(encoder_->input_texture(), staging_.Get());
        return encoder_->encode(force_key_frame);
    }

    std::vector<EncodedVideoFrame> drain() override { return encoder_->drain(); }
    bool reconfigure_bitrate(std::uint32_t bitrate_bps) override { return encoder_->reconfigure_bitrate(bitrate_bps); }
    std::string_view name() const noexcept override { return encoder_->name(); }
    std::uint32_t profile_level_id() const noexcept override { return encoder_->profile_level_id(); }

private:
    std::uint32_t width_;
    std::uint32_t height_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    std::unique_ptr<VideoEncoder> encoder_;
    ComPtr<ID3D11Texture2D> staging_;
};

} // namespace

std::unique_ptr<CpuVideoEncoder> create_cpu_video_encoder(
    VideoCodec codec, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    ComPtr<IDXGIFactory1> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    std::string last_error = "no NVIDIA adapter found";
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT status = factory->EnumAdapters1(index, &adapter);
        if (status == DXGI_ERROR_NOT_FOUND) break;
        check_hr(status, "EnumAdapters1");
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description)) || description.VendorId != 0x10DE) continue;
        try {
            return std::make_unique<CpuNvencEncoder>(adapter.Get(), codec, width, height,
                                                     fps, bitrate_bps, rate_control, quality);
        } catch (const std::exception& error) {
            last_error = error.what();
        }
    }
    throw std::runtime_error("GDI NVENC " + std::string(video_codec_name(codec)) + ": " + last_error);
}

} // namespace remoe
