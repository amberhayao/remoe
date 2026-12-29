#pragma once

#include "capture_result.h"
#include "input_desktop_thread.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

namespace remoe {

class DesktopCapture {
public:
    enum class DesktopPolicy { FollowInputDesktop, DefaultOnly };
    explicit DesktopCapture(std::uint32_t output_index, std::wstring monitor_path = {},
                            std::wstring virtual_instance = {},
                            DesktopPolicy desktop_policy = DesktopPolicy::FollowInputDesktop);

    DesktopCapture(const DesktopCapture&) = delete;
    DesktopCapture& operator=(const DesktopCapture&) = delete;

    [[nodiscard]] std::wstring source_name() const;
    [[nodiscard]] ID3D11Device* device() const noexcept { return device_.Get(); }
    [[nodiscard]] ID3D11DeviceContext* context() const noexcept { return context_.Get(); }
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] std::int32_t left() const noexcept { return left_; }
    [[nodiscard]] std::int32_t top() const noexcept { return top_; }

    // Recreate desktop duplication and video processing on another D3D11 device
    // belonging to the same output adapter (used by oneVPL's internal device).
    void use_device(ID3D11Device* device);
    // Caller must destroy its encoder first and serialize display-geometry readers.
    void reset_device();
    // Let the next probe reopen the same bound output without replacing the device.
    void release_duplication();
    // Stage a new device for the same configured monitor and desktop geometry.
    [[nodiscard]] std::unique_ptr<DesktopCapture> reopen_same_output();

    // Copy a cached desktop image into an encoder surface (BGRA or NV12).
    void copy_frame(ID3D11Texture2D* source, ID3D11Texture2D* destination);

    // NoFrame is a healthy timeout; InvalidFrame had no usable image. Neither
    // invalid frames nor transient desktop loss consume the media rebuild budget.
    // Unexpected COM/device errors still throw.
    CaptureResult acquire_frame(ID3D11Texture2D* destination, std::uint32_t content_width,
                                std::uint32_t content_height, std::chrono::milliseconds timeout);

    // Keep the recorder's legacy contract, including its capture exceptions.
    bool acquire(ID3D11Texture2D* destination, std::uint32_t content_width,
                 std::uint32_t content_height, std::chrono::milliseconds timeout) {
        return acquire_frame_impl(destination, content_width, content_height, timeout,
                                  capture_detail::DuplicationMode::Legacy) == CaptureResult::Frame;
    }

    [[nodiscard]] bool take_recovered() noexcept { return std::exchange(recovered_, false); }

private:
    void initialize_device();
    CaptureResult acquire_frame_impl(ID3D11Texture2D* destination, std::uint32_t content_width,
                                    std::uint32_t content_height, std::chrono::milliseconds timeout,
                                    capture_detail::DuplicationMode mode);
    CaptureResult acquire_on_desktop(ID3D11Texture2D* destination, std::uint32_t content_width,
                                      std::uint32_t content_height, std::chrono::milliseconds timeout,
                                      capture_detail::DuplicationMode mode);
    void create_duplication();
    [[nodiscard]] HRESULT try_create_duplication();
    void scale_texture(ID3D11Texture2D* source, ID3D11Texture2D* destination,
                       std::uint32_t source_width, std::uint32_t source_height,
                       std::uint32_t destination_width, std::uint32_t destination_height,
                       DXGI_FORMAT source_format, DXGI_FORMAT destination_format);

    std::uint32_t output_index_ = 0;
    std::wstring physical_monitor_path_;
    std::wstring virtual_instance_;
    std::wstring bound_source_name_;
    DesktopPolicy desktop_policy_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::int32_t left_ = 0;
    std::int32_t top_ = 0;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter_;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_device_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> video_enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> video_processor_;
    std::uint32_t scaler_source_width_ = 0;
    std::uint32_t scaler_source_height_ = 0;
    std::uint32_t scaler_destination_width_ = 0;
    std::uint32_t scaler_destination_height_ = 0;
    DXGI_FORMAT scaler_source_format_ = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT scaler_destination_format_ = DXGI_FORMAT_UNKNOWN;
    unsigned long long desktop_generation_ = 0;
    bool recovered_ = false;
    // Destroy/join this worker before releasing D3D resources above.
    InputDesktopThread desktop_thread_;
};

} // namespace remoe
