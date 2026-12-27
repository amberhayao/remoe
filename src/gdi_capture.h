#pragma once

#include <Windows.h>
#include "capture_result.h"
#include "input_desktop_thread.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace remoe {

class GdiCapture {
public:
    explicit GdiCapture(std::uint32_t output_index, std::wstring physical_monitor_path = {});
    ~GdiCapture();

    GdiCapture(const GdiCapture&) = delete;
    GdiCapture& operator=(const GdiCapture&) = delete;

    CaptureResult acquire_frame(std::chrono::milliseconds timeout);
    void reset_device();
    void set_cursor_compositing_enabled(bool enabled) noexcept {
        cursor_compositing_enabled_ = enabled;
    }

    [[nodiscard]] const std::uint8_t* pixels() const noexcept {
        return static_cast<const std::uint8_t*>(pixels_);
    }
    [[nodiscard]] std::uint32_t stride() const noexcept { return width_ * 4; }
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] std::int32_t left() const noexcept { return left_; }
    [[nodiscard]] std::int32_t top() const noexcept { return top_; }
    [[nodiscard]] const std::wstring& device_name() const noexcept { return device_name_; }

    [[nodiscard]] bool take_recovered() noexcept { return std::exchange(recovered_, false); }

private:
    void resolve_output(std::uint32_t output_index);
    void create_resources();
    void release_resources() noexcept;
    void draw_cursor();

    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::int32_t left_ = 0;
    std::int32_t top_ = 0;
    std::wstring device_name_;
    std::wstring physical_monitor_path_;
    HDC screen_dc_ = nullptr;
    HDC memory_dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ previous_bitmap_ = nullptr;
    void* pixels_ = nullptr;
    bool cursor_compositing_enabled_ = true;
    unsigned long long desktop_generation_ = 0;
    bool recovered_ = false;
    bool warning_shown_ = false;
    InputDesktopThread desktop_thread_;
};

} // namespace remoe
