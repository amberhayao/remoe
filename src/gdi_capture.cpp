#include "gdi_capture.h"

#include "display_enum.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace remoe {
namespace {

struct MonitorDescription {
    RECT rectangle{};
    std::wstring device_name;
};

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
    MONITORINFOEXW information{};
    information.cbSize = sizeof(information);
    if (!GetMonitorInfoW(monitor, &information)) return TRUE;
    auto& monitors = *reinterpret_cast<std::vector<MonitorDescription>*>(context);
    monitors.push_back({information.rcMonitor, information.szDevice});
    return TRUE;
}

// The live monitor list, in the order EnumDisplayMonitors reports them.
//
// This order is the one --output indexes into for a GDI capture. It is NOT the
// DXGI order (that is what the DD capture and --list-displays report), and it
// changes when monitors are added or removed - the virtual display appearing and
// disappearing is the usual cause here.
std::vector<MonitorDescription> live_monitors() {
    std::vector<MonitorDescription> monitors;
    if (!EnumDisplayMonitors(nullptr, nullptr, collect_monitor,
                             reinterpret_cast<LPARAM>(&monitors))) {
        return {};
    }
    return monitors;
}

std::runtime_error win32_error(const char* operation, DWORD error = GetLastError()) {
    return std::runtime_error(std::string(operation) + " failed, Win32 error " +
                              std::to_string(error));
}

} // namespace

GdiCapture::GdiCapture(std::uint32_t output_index) : output_index_(output_index) {
    SetProcessDPIAware();

    screen_dc_ = GetDC(nullptr);
    if (!screen_dc_) throw win32_error("GetDC(NULL)");
    memory_dc_ = CreateCompatibleDC(screen_dc_);
    if (!memory_dc_) throw win32_error("CreateCompatibleDC");

    try {
        if (!resolve_target()) {
            throw std::runtime_error("no capturable monitor for GDI output index " +
                                     std::to_string(output_index_));
        }
        if (!ensure_buffer()) {
            throw win32_error("CreateDIBSection");
        }
    } catch (...) {
        release_resources();
        throw;
    }
}

GdiCapture::~GdiCapture() {
    release_resources();
}

void GdiCapture::release_resources() noexcept {
    if (memory_dc_ && previous_bitmap_ && previous_bitmap_ != HGDI_ERROR) {
        SelectObject(memory_dc_, previous_bitmap_);
    }
    if (bitmap_) DeleteObject(bitmap_);
    if (memory_dc_) DeleteDC(memory_dc_);
    if (screen_dc_) ReleaseDC(nullptr, screen_dc_);
    previous_bitmap_ = nullptr;
    bitmap_ = nullptr;
    memory_dc_ = nullptr;
    screen_dc_ = nullptr;
    pixels_ = nullptr;
    buffer_stride_ = 0;
    buffer_width_ = 0;
    buffer_height_ = 0;
}

bool GdiCapture::resolve_target() {
    const auto monitors = live_monitors();
    if (monitors.empty()) return false;

    // Resolve the index through the same list the DD capture and
    // --list-displays use (DXGI order), then find that monitor by device name.
    // Indexing EnumDisplayMonitors directly here was wrong: that list is in a
    // different order, so a GDI host captured a different screen than the index
    // asked for - the picture and the input coordinate base disagreed and the
    // mouse landed on the wrong place.
    const auto outputs = enumerate_display_outputs();
    const DisplayOutput* selected_output = find_display_output(outputs, output_index_);

    const MonitorDescription* selected = nullptr;
    if (selected_output && !selected_output->device_name.empty()) {
        for (const auto& monitor : monitors) {
            if (monitor.device_name == selected_output->device_name) {
                selected = &monitor;
                break;
            }
        }
    }

    // Fall back to positional indexing when DXGI could not name the display
    // (an empty device name, or a monitor DXGI no longer lists). That keeps a
    // capture alive on a machine where DXGI reports nothing useful, at the cost
    // of the two orders disagreeing again - which is exactly the old behaviour.
    if (!selected) {
        if (output_index_ >= monitors.size()) return false;
        selected = &monitors[output_index_];
    }

    const auto width = static_cast<std::uint32_t>(selected->rectangle.right -
                                                  selected->rectangle.left);
    const auto height = static_cast<std::uint32_t>(selected->rectangle.bottom -
                                                   selected->rectangle.top);
    if (width == 0 || height == 0) return false;

    left_ = selected->rectangle.left;
    top_ = selected->rectangle.top;
    width_ = width;
    height_ = height;
    device_name_ = selected->device_name;
    return true;
}

bool GdiCapture::ensure_buffer() {
    if (bitmap_ && buffer_width_ == width_ && buffer_height_ == height_) return true;

    // Reallocate. The old bitmap has to be deselected before it can be deleted,
    // and pixels_ must not be used again until CreateDIBSection hands us a new
    // one - so drop the stale pointer first.
    if (memory_dc_ && previous_bitmap_ && previous_bitmap_ != HGDI_ERROR) {
        SelectObject(memory_dc_, previous_bitmap_);
        previous_bitmap_ = nullptr;
    }
    if (bitmap_) {
        DeleteObject(bitmap_);
        bitmap_ = nullptr;
    }
    pixels_ = nullptr;

    BITMAPINFO bitmap_information{};
    bitmap_information.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap_information.bmiHeader.biWidth = static_cast<LONG>(width_);
    bitmap_information.bmiHeader.biHeight = -static_cast<LONG>(height_);
    bitmap_information.bmiHeader.biPlanes = 1;
    bitmap_information.bmiHeader.biBitCount = 32;
    bitmap_information.bmiHeader.biCompression = BI_RGB;
    bitmap_ = CreateDIBSection(screen_dc_, &bitmap_information, DIB_RGB_COLORS,
                               &pixels_, nullptr, 0);
    if (!bitmap_ || !pixels_) return false;

    previous_bitmap_ = SelectObject(memory_dc_, bitmap_);
    if (!previous_bitmap_ || previous_bitmap_ == HGDI_ERROR) return false;

    buffer_width_ = width_;
    buffer_height_ = height_;
    buffer_stride_ = width_ * 4;
    return true;
}

bool GdiCapture::acquire(std::chrono::milliseconds, bool& no_frame) {
    // This back end has no "nothing new" state: BitBlt re-reads the pixels every
    // call, so a still screen yields a frame just like a moving one. Every false
    // return below is a real failure. See gdi_capture.h.
    no_frame = false;

    // Re-resolve every frame. Two things can have changed since the last call:
    // the monitor set (so the index may point somewhere else, or nowhere) and
    // the geometry of the monitor at that index. Both are absorbed here rather
    // than throwing, so the session loop stays alive - it decides what to do
    // with a geometry change.
    if (!resolve_target()) return false;
    if (!ensure_buffer()) return false;

    if (!BitBlt(memory_dc_, 0, 0, static_cast<int>(width_), static_cast<int>(height_),
                screen_dc_, left_, top_, SRCCOPY | CAPTUREBLT)) {
        // A failed BitBlt means the target went away between resolve and blit.
        // Report it as "no frame" instead of throwing: the caller retries.
        return false;
    }
    if (cursor_compositing_enabled_) draw_cursor();
    GdiFlush();
    return true;
}

void GdiCapture::draw_cursor() {
    CURSORINFO cursor_information{};
    cursor_information.cbSize = sizeof(cursor_information);
    if (!GetCursorInfo(&cursor_information) ||
        (cursor_information.flags & CURSOR_SHOWING) == 0 ||
        !cursor_information.hCursor) {
        return;
    }

    ICONINFO icon_information{};
    if (!GetIconInfo(cursor_information.hCursor, &icon_information)) return;
    const int x = cursor_information.ptScreenPos.x - left_ -
                  static_cast<int>(icon_information.xHotspot);
    const int y = cursor_information.ptScreenPos.y - top_ -
                  static_cast<int>(icon_information.yHotspot);
    DrawIconEx(memory_dc_, x, y, cursor_information.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    if (icon_information.hbmMask) DeleteObject(icon_information.hbmMask);
    if (icon_information.hbmColor) DeleteObject(icon_information.hbmColor);
}

} // namespace remoe
