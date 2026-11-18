#include "video_window.h"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
namespace remoe {
struct VideoWindowPresentationTest {
    static HWND hwnd(VideoWindow& w) { return w.window_; }
    static void lose_signal(VideoWindow& w) {
        CloseHandle(w.frame_latency_waitable_);
        w.frame_latency_waitable_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!w.frame_latency_waitable_) throw std::runtime_error("CreateEvent failed");
    }
};
}
void pump() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
}
int main() {
    try {
        remoe::VideoWindow window(320, 240);
        const HWND hwnd = remoe::VideoWindowPresentationTest::hwnd(window);
        ShowWindow(hwnd, SW_RESTORE);
        SetWindowPos(hwnd, nullptr, 0, 0, 640, 480, SWP_NOMOVE | SWP_NOZORDER);
        pump();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 320; desc.Height = 240; desc.MipLevels = 1; desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12; desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_DECODER;
        std::vector<unsigned char> pixels(320 * 240 * 3 / 2, 128);
        D3D11_SUBRESOURCE_DATA data{pixels.data(), 320, 0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (FAILED(window.device()->CreateTexture2D(&desc, &data, &texture))) throw std::runtime_error("NV12 texture creation failed");
        const auto present_for = [&](auto duration) {
            unsigned count = 0;
            const auto deadline = std::chrono::steady_clock::now() + duration;
            do {
                pump();
                if (window.present(texture.Get(), 320, 240)) ++count;
                std::this_thread::sleep_for(5ms);
            } while (std::chrono::steady_clock::now() < deadline);
            return count;
        };
        if (present_for(500ms) < 2) throw std::runtime_error("initial presentation failed");
        for (int i = 0; i < 3; ++i) {
            ShowWindow(hwnd, SW_MINIMIZE); pump();
            if (present_for(100ms) != 0) throw std::runtime_error("minimized window consumed frames");
            ShowWindow(hwnd, SW_RESTORE); pump();
            if (present_for(500ms) < 2) throw std::runtime_error("presentation did not resume after minimize");
        }
        // Inject a permanently unsignaled wait handle, while keeping a real
        // Intel D3D11 video processor and DXGI swapchain. This is the old
        // permanent-freeze path even though decoded textures keep arriving.
        remoe::VideoWindowPresentationTest::lose_signal(window);
        if (present_for(1200ms) < 3) throw std::runtime_error("lost latency signal froze real DXGI presentation");
        window.request_close(); pump();
        std::cout << "Intel D3D11: presentation, three minimize/restore cycles and missing-signal recovery passed\n";
        return 0;
    } catch (const remoe::IntelGraphicsAdapterNotFound& e) {
        std::cout << "SKIP: " << e.what() << '\n';
        return 77;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
