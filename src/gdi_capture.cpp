#include "gdi_capture.h"
#include "physical_display.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace remoe {
namespace {

struct MonitorSelection {
    const std::wstring& source_name;
    std::uint32_t remaining;
    MONITORINFOEXW selected{};
    bool found = false;
};

BOOL CALLBACK select_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
    MONITORINFOEXW information{};
    information.cbSize = sizeof(information);
    if (!GetMonitorInfoW(monitor, &information)) return TRUE;
    auto& selection = *reinterpret_cast<MonitorSelection*>(context);
    if (!selection.source_name.empty()) {
        if (!display_detail::same_display_name(information.szDevice, selection.source_name.c_str())) return TRUE;
    } else if (selection.remaining != 0) {
        --selection.remaining;
        return TRUE;
    }
    selection.selected = information;
    selection.found = true;
    return FALSE;
}

std::runtime_error win32_error(const char* operation, DWORD error = GetLastError()) {
    return std::runtime_error(std::string(operation) + " failed, Win32 error " +
                              std::to_string(error));
}

} // namespace

GdiCapture::GdiCapture(std::uint32_t output_index, std::wstring physical_monitor_path)
    : physical_monitor_path_(std::move(physical_monitor_path)) {
    SetProcessDPIAware();
    resolve_output(output_index);
}

void GdiCapture::resolve_output(std::uint32_t output_index) {
    const std::wstring physical_source = physical_monitor_path_.empty() ? std::wstring{} :
        resolve_physical_display_source(physical_monitor_path_);
    MonitorSelection selection{physical_source, output_index};
    if (!EnumDisplayMonitors(nullptr, nullptr, select_monitor,
                             reinterpret_cast<LPARAM>(&selection)) && !selection.found) {
        throw win32_error("EnumDisplayMonitors");
    }
    if (!selection.found) {
        throw std::runtime_error(physical_source.empty() ? "GDI display output index is out of range" :
                                                           "selected physical display has no attached GDI monitor");
    }

    const RECT& rectangle = selection.selected.rcMonitor;
    if (rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top) {
        throw std::runtime_error("selected GDI display has invalid dimensions");
    }
    device_name_ = selection.selected.szDevice;
    left_ = rectangle.left;
    top_ = rectangle.top;
    width_ = static_cast<std::uint32_t>(rectangle.right - rectangle.left);
    height_ = static_cast<std::uint32_t>(rectangle.bottom - rectangle.top);
}

void GdiCapture::create_resources() {
    try {
        screen_dc_ = GetDC(nullptr);
        if (!screen_dc_) throw win32_error("GetDC(NULL)");
        memory_dc_ = CreateCompatibleDC(screen_dc_);
        if (!memory_dc_) throw win32_error("CreateCompatibleDC");

        BITMAPINFO bitmap_information{};
        bitmap_information.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap_information.bmiHeader.biWidth = static_cast<LONG>(width_);
        bitmap_information.bmiHeader.biHeight = -static_cast<LONG>(height_);
        bitmap_information.bmiHeader.biPlanes = 1;
        bitmap_information.bmiHeader.biBitCount = 32;
        bitmap_information.bmiHeader.biCompression = BI_RGB;
        bitmap_ = CreateDIBSection(screen_dc_, &bitmap_information, DIB_RGB_COLORS,
                                   &pixels_, nullptr, 0);
        if (!bitmap_ || !pixels_) throw win32_error("CreateDIBSection");
        previous_bitmap_ = SelectObject(memory_dc_, bitmap_);
        if (!previous_bitmap_ || previous_bitmap_ == HGDI_ERROR) {
            throw win32_error("SelectObject(capture bitmap)");
        }
    } catch (...) {
        release_resources();
        throw;
    }
}

GdiCapture::~GdiCapture() {
    desktop_thread_.run([&](InputDesktopThread::State) { release_resources(); });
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
}

void GdiCapture::reset_device() {
    desktop_thread_.run([&](InputDesktopThread::State) {
        release_resources();
        if (!physical_monitor_path_.empty()) resolve_output(0);
        recovered_ = true;
    });
}

CaptureResult GdiCapture::acquire_frame(std::chrono::milliseconds) {
    CaptureResult result = CaptureResult::Unavailable;
    desktop_thread_.run([&](InputDesktopThread::State state) {
        if (desktop_generation_ != state.generation || !state.available) {
            release_resources();
            desktop_generation_ = state.generation;
        }
        if (!state.available) return;
        try {
            if (!screen_dc_) { create_resources(); recovered_ = true; }
            if (!BitBlt(memory_dc_, 0, 0, static_cast<int>(width_), static_cast<int>(height_),
                        screen_dc_, left_, top_, SRCCOPY | CAPTUREBLT)) {
                throw win32_error("BitBlt(desktop capture)");
            }
            if (cursor_compositing_enabled_) draw_cursor();
            GdiFlush();
            result = CaptureResult::Frame;
            warning_shown_ = false;
        } catch (const std::exception& error) {
            release_resources();
            if (!warning_shown_) std::cerr << "GDI capture waiting for desktop: " << error.what() << '\n';
            warning_shown_ = true;
        }
    });
    // BitBlt reads even a static screen; GDI never reports NoFrame.
    return result;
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
