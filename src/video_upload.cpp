#include "video_upload.h"

#include "video_yuv420.h"

#include <stdexcept>
#include <utility>

namespace remoe {

VideoUpload::VideoUpload(ID3D11Device* device) : device_(device) {
    device_->GetImmediateContext(&context_);
    if (!context_) throw std::runtime_error("D3D11 immediate context is unavailable");
}

void VideoUpload::ensure_textures(std::uint32_t width, std::uint32_t height, DXGI_FORMAT format) {
    if (target_ && layout_.Width == width && layout_.Height == height && layout_.Format == format) return;

    D3D11_TEXTURE2D_DESC description{};
    description.Width = width;
    description.Height = height;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = format;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_DECODER;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    if (FAILED(device_->CreateTexture2D(&description, nullptr, &target))) {
        throw std::runtime_error("Could not create the D3D11 video processor input texture");
    }
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&description, nullptr, &staging))) {
        throw std::runtime_error("Could not create the D3D11 video upload texture");
    }
    target_ = std::move(target);
    staging_ = std::move(staging);
    layout_ = description;
}

ID3D11Texture2D* VideoUpload::upload(std::span<const std::uint8_t> bytes, std::size_t pitch,
                                    std::uint32_t width, std::uint32_t height, DXGI_FORMAT format) {
    constexpr auto max_size = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (!width || !height || width > max_size || height > max_size ||
        (format != DXGI_FORMAT_NV12 && format != DXGI_FORMAT_P010)) {
        throw std::runtime_error("Unsupported video plane dimensions or format");
    }
    const auto padded_width = (width + 1) & ~1u;
    const auto padded_height = (height + 1) & ~1u;
    ensure_textures(padded_width, padded_height, format);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_WRITE, 0, &mapped))) {
        throw std::runtime_error("Could not map the D3D11 video upload texture");
    }
    const auto destination_size = static_cast<std::size_t>(mapped.RowPitch) *
                                  (padded_height + padded_height / 2);
    const bool copied = copy_video_yuv420(bytes, pitch,
        {static_cast<std::uint8_t*>(mapped.pData), destination_size}, mapped.RowPitch,
        padded_width * (format == DXGI_FORMAT_P010 ? 2u : 1u), height);
    context_->Unmap(staging_.Get(), 0);
    if (!copied) throw std::runtime_error("Invalid decoded video plane layout");
    context_->CopyResource(target_.Get(), staging_.Get());
    return target_.Get();
}

} // namespace remoe
