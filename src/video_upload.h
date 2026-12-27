#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <span>

namespace remoe {

// Upload on the same immediate context as the presenter. CopyResource and
// VideoProcessorBlt are submitted in order before the next upload.
class VideoUpload {
public:
    explicit VideoUpload(ID3D11Device* device);
    ID3D11Texture2D* upload(std::span<const std::uint8_t> bytes, std::size_t pitch,
                            std::uint32_t width, std::uint32_t height, DXGI_FORMAT format);

private:
    void ensure_textures(std::uint32_t width, std::uint32_t height, DXGI_FORMAT format);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target_;
    D3D11_TEXTURE2D_DESC layout_{};
};

} // namespace remoe
