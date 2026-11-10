#include "desktop_capture.h"
#include <iostream>
#include <memory>
#include <stdexcept>

void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void acquire_one(remoe::DesktopCapture& capture) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = capture.width();
    desc.Height = capture.height();
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    require(SUCCEEDED(capture.device()->CreateTexture2D(&desc, nullptr, &texture)), "Create capture test surface");
    for (int i = 0; i < 20; ++i) {
        if (capture.acquire(texture.Get(), desc.Width, desc.Height, std::chrono::milliseconds(100))) return;
    }
    throw std::runtime_error("No desktop frame within 2 seconds");
}
int main() {
    std::unique_ptr<remoe::DesktopCapture> capture;
    try { capture = std::make_unique<remoe::DesktopCapture>(0); }
    catch (const std::exception& e) {
        std::cerr << "SKIP: interactive D3D11/DXGI display unavailable: " << e.what() << '\n';
        return 77;
    }
    try {
        acquire_one(*capture);
        require(capture->take_recovered(), "Initial frame requests key frame");
        require(!capture->take_recovered(), "Recovery notification consumed exactly once");
        for (int i = 0; i < 2; ++i) {
            Microsoft::WRL::ComPtr<ID3D11Device> old_device = capture->device();
            capture->reset_device();
            require(capture->device() != old_device.Get(), "Allocate a fresh D3D11 device");
            acquire_one(*capture);
            require(capture->take_recovered(), "Rebuilt device requests key frame");
        }
        std::cout << "Desktop capture survived two full device rebuilds without restarting its owner.\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
