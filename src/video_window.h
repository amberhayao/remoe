#pragma once

#include "presentation_gate.h"
#include "protocol.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>

namespace remoe {

class VideoWindow {
public:
    VideoWindow(std::uint32_t width, std::uint32_t height, bool weak_network = false);
    ~VideoWindow();

    VideoWindow(const VideoWindow&) = delete;
    VideoWindow& operator=(const VideoWindow&) = delete;

    // Decoder probes must use the same adapter and video support as playback.
    static Microsoft::WRL::ComPtr<ID3D11Device> create_render_device(
        Microsoft::WRL::ComPtr<IDXGIFactory2>* factory_out = nullptr);
    [[nodiscard]] ID3D11Device* device() const noexcept { return device_.Get(); }
    [[nodiscard]] bool running() const noexcept { return running_; }
    [[nodiscard]] const std::atomic_bool* running_flag() const noexcept { return &running_; }
    void stop() noexcept { running_ = false; }
    void request_close() noexcept;
    void request_reconnect() noexcept;
    void notify_first_frame() noexcept;
    [[nodiscard]] bool reconnect_requested() const noexcept { return reconnect_requested_; }
    bool wait_for_reconnect(DWORD milliseconds);
    void resume_playback();
    void detach_session() noexcept;
    int message_loop();
    void update_transfer_statistics(double video_mbps, double network_mb_per_second) noexcept;
    // ★ The codec the host actually announced — StreamHeader is the authority for it. Shown on
    // the title bar so "which codec am I running?" is answerable at a glance. The title used to
    // hard-code "AV1", so it claimed AV1 even on sessions that had correctly negotiated H264.
    void set_codec_name(std::wstring name);
    void update_frame_age(double age_ms) noexcept;
    void set_input_callback(std::function<bool(const protocol::InputEvent&)> callback);
    void set_download_callback(std::function<std::wstring(HWND, bool)> callback);
    void update_weak_network_status(bool rtp_received, std::uint32_t host_target_bps,
                                    bool target_changed) noexcept;

    // Called by the decoder thread. True only when DXGI accepted a frame.
    bool present(ID3D11Texture2D* texture, std::uint32_t width, std::uint32_t height);

private:
    friend struct VideoWindowLifecycleTest;
    VideoWindow() = default;
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    void create_device_and_swapchain(std::uint32_t width, std::uint32_t height);
    void resize_swapchain(std::uint32_t width, std::uint32_t height);
    void ensure_video_processor(std::uint32_t input_width, std::uint32_t input_height,
                                std::uint32_t output_width, std::uint32_t output_height);
    bool send_mouse_move(LONG x, LONG y);
    bool send_relative_delta(int dx, int dy);
    void toggle_mouse_capture();
    void enable_mouse_capture();
    void disable_mouse_capture();
    void set_raw_mouse_capture(bool enabled);
    void send_mouse_button(protocol::InputType type, bool release);
    void send_keyboard(LPARAM key_data, bool release);
    void release_local_inputs();
    bool send_input(protocol::InputEvent event);
    void refresh_title() noexcept;
    void refresh_download(bool clicked);
    void clear_download() noexcept;

    HWND window_ = nullptr;
    std::atomic_bool running_{true};
    bool reconnect_requested_ = false;
    bool waiting_for_frame_ = false;
    const bool weak_network_ = false;
    std::atomic_bool rtp_received_{false};
    std::atomic_bool host_target_changed_{false};
    std::atomic_uint32_t host_target_bps_{0};
    std::atomic<double> frame_age_ms_{0.0};
    std::atomic<double> video_mbps_{0.0};
    std::wstring codec_name_ = L"AV1";
    std::atomic<double> network_mb_per_second_{0.0};
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapchain_;
    HANDLE frame_latency_waitable_ = nullptr;
    PresentationGate presentation_gate_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_device_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> video_enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> video_processor_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_view_;
    std::uint32_t swapchain_width_ = 0;
    std::uint32_t swapchain_height_ = 0;
    std::uint32_t processor_input_width_ = 0;
    std::uint32_t processor_input_height_ = 0;
    std::uint32_t processor_output_width_ = 0;
    std::uint32_t processor_output_height_ = 0;
    std::atomic_uint32_t video_width_{0};
    std::atomic_uint32_t video_height_{0};
    // Keyboard has no other visible acknowledgement on this side, and "I pressed a key and
    // nothing happened" cannot be told apart from "this window never had keyboard focus"
    // without one. Shown in the title bar.
    std::atomic_uint32_t keyboard_events_{0};
    // Mouse capture: the system pointer is hidden and parked at the centre of the picture, and
    // motion is sent as deltas. Required by 3D games, which clip the cursor to their window and
    // read relative input — absolute injection cannot turn their view.
    std::atomic_bool mouse_captured_{false};
    // The last key seen, shown on the title bar. That scan code is exactly what the host puts
    // into SendInput, so comparing it with what the remote window receives is the only way to
    // separate "wrong scan code" from "target ignores synthetic input".
    std::atomic_uint32_t last_key_scan_{0};
    std::atomic_bool last_key_release_{false};
    // What the hotkey check actually saw. Shown on the title bar so "the hotkey does nothing"
    // can be answered without guessing: if VK shows 4D and m shows 3 (Ctrl+Alt) then the keys
    // DID arrive and the fault is in the trigger; if VK never changes, they never arrived.
    std::atomic_uint32_t last_key_vk_{0};
    std::atomic_uint32_t last_modifiers_{0}; // bit0 ctrl, bit1 alt, bit2 shift, bit3 win
    std::function<bool(const protocol::InputEvent&)> input_callback_;
    std::function<std::wstring(HWND, bool)> download_callback_;
    HMENU download_menu_ = nullptr;
    std::wstring download_label_;
    std::uint32_t input_sequence_ = 0;
    std::unordered_set<std::uint32_t> pressed_keys_;
    std::unordered_set<protocol::InputType> pressed_buttons_;
};

} // namespace remoe
