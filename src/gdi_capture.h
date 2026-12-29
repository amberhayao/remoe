#pragma once

#include <Windows.h>

#include <chrono>
#include <cstdint>
#include <string>

namespace remoe {

// GDI desktop capture of one monitor.
//
// The geometry (left/top/width/height) is NOT cached across frames. It is
// re-read from EnumDisplayMonitors on every acquire(), because the monitor set
// can change while the host is running (a physical monitor is switched off, the
// virtual display is enabled/disabled) and a stale rectangle makes BitBlt grab a
// region that no longer exists - the part outside the real desktop then stays
// frozen on screen while the rest keeps refreshing. Re-reading every frame also
// lets the session loop notice a genuine geometry change and resize the encoder
// (see the hot-resize path in main.cpp).
class GdiCapture {
public:
    explicit GdiCapture(std::uint32_t output_index);
    ~GdiCapture();

    GdiCapture(const GdiCapture&) = delete;
    GdiCapture& operator=(const GdiCapture&) = delete;

    // Captures the target monitor. The target is resolved against the CURRENT
    // monitor list, so an index that was pointing at monitor A can start
    // pointing at monitor B once A disappears - that is intentional and it is
    // what keeps a headless host alive when the only physical monitor goes away.
    //
    // Returns true on success. Returns false when the target cannot be resolved
    // right now (no monitors at all, index out of range, BitBlt failed): the
    // caller drops the frame and retries, exactly like a timeout. A geometry
    // change between calls is reported through width()/height()/left()/top().
    //
    // `no_frame` mirrors DesktopCapture::acquire()'s out-parameter so the shared
    // session loop can treat both back ends the same way. This back end never
    // sets it: BitBlt always produces an image (a static screen simply reproduces
    // the same pixels), so there is no "nothing new" state to report - every
    // false return here is a genuine failure. ★ That difference is the whole
    // reason the DD host used to stutter where this one did not: see the note on
    // the DD acquire().
    bool acquire(std::chrono::milliseconds timeout, bool& no_frame);

    // Nothing to release - this back end holds no exclusive resource on the
    // display, which is why rebuilding it never fails. Present so the loop's
    // rebuild path can call it on either back end.
    void release_output() noexcept {}

    void set_cursor_compositing_enabled(bool enabled) noexcept {
        cursor_compositing_enabled_ = enabled;
    }
    // Read back so a capture rebuilt mid-session (see the recovery block in the
    // session loop) keeps the choice the current client already made instead of
    // reverting to the constructor default.
    [[nodiscard]] bool cursor_compositing_enabled() const noexcept {
        return cursor_compositing_enabled_;
    }

    // ★ 0.8.12: 与 DesktopCapture 同名同语义，好让 main.cpp 的光标诊断一视同仁
    //   （不必为两个后端各写一份 #if）。
    //
    // GDI 这边：画光标是 DrawIconEx 现取现画，**没有**"运行期建的管线"这回事 ⇒
    // 永远不会"建失败"；而形状也是系统现给的 ⇒ 永远算就绪。
    [[nodiscard]] bool cursor_pipeline_failed() const noexcept { return false; }
    [[nodiscard]] bool cursor_texture_ready() const noexcept { return true; }

    [[nodiscard]] const std::uint8_t* pixels() const noexcept {
        return static_cast<const std::uint8_t*>(pixels_);
    }
    // Pixels per row of the buffer that pixels() points at. This is the
    // ALLOCATED stride, which can exceed width() * 4 while a resize is pending,
    // so callers must keep using stride() rather than recomputing width() * 4.
    [[nodiscard]] std::uint32_t buffer_stride() const noexcept { return buffer_stride_; }
    [[nodiscard]] std::uint32_t stride() const noexcept { return width_ * 4; }
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] std::int32_t left() const noexcept { return left_; }
    [[nodiscard]] std::int32_t top() const noexcept { return top_; }
    [[nodiscard]] const std::wstring& device_name() const noexcept { return device_name_; }

private:
    void release_resources() noexcept;
    void draw_cursor();
    // Resolves output_index_ to a monitor and sets left_/top_/width_/height_ and
    // device_name_. Returns false when there is nothing to capture.
    //
    // The index is interpreted in DXGI order - the same list --output uses for
    // the DD host and what --list-displays prints - and the monitor is then
    // looked up by device name. Indexing EnumDisplayMonitors positionally was
    // wrong: that list has its own order, so a GDI host captured a different
    // screen than the index asked for and the mouse mapped onto the wrong place.
    // buffer_stride_ is left untouched.
    [[nodiscard]] bool resolve_target();
    // Makes the DIB section match width_/height_ (no-op when it already does).
    // Returns false if the bitmap could not be recreated.
    [[nodiscard]] bool ensure_buffer();

    std::uint32_t output_index_ = 0;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::int32_t left_ = 0;
    std::int32_t top_ = 0;
    std::wstring device_name_;
    HDC screen_dc_ = nullptr;
    HDC memory_dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ previous_bitmap_ = nullptr;
    void* pixels_ = nullptr;
    std::uint32_t buffer_stride_ = 0;
    std::uint32_t buffer_width_ = 0;
    std::uint32_t buffer_height_ = 0;
    bool cursor_compositing_enabled_ = true;
};

} // namespace remoe
