#pragma once

#include "physical_display.h"
#include "confirmed_file_clipboard.h"

#include <optional>
#include <stdexcept>

namespace remoe {

enum class HostDisplayMode { Automatic, FixedPhysical, ManageVirtual };

struct HostDisplaySelection {
    std::optional<std::uint32_t> physical_display;
    std::wstring monitor_path;
    std::wstring vdd_device;
    bool clipboard_history = false;
    bool send_system_audio = false;
    HostFileClipboardMode file_clipboard_mode = HostFileClipboardMode::Disabled;
};

inline std::optional<std::uint32_t> host_display_index(
    std::span<const PhysicalDisplay> displays, const std::wstring& monitor_path) {
    if (monitor_path.empty()) return std::nullopt;
    try {
        const auto& display = display_detail::find_physical_display(displays, monitor_path);
        return static_cast<std::uint32_t>(&display - displays.data());
    } catch (const std::runtime_error&) {
        return std::nullopt;
    }
}

inline HostDisplaySelection choose_host_display(HostDisplayMode mode,
    std::span<const PhysicalDisplay> displays, const std::wstring& monitor_path,
    std::wstring_view vdd_device, bool clipboard_history) {
    HostDisplaySelection result;
    result.clipboard_history = clipboard_history;
    if (mode == HostDisplayMode::FixedPhysical) {
        result.physical_display = host_display_index(displays, monitor_path);
        if (!result.physical_display) {
            throw std::runtime_error("Choose a currently active physical display. Refresh the list if it has changed.");
        }
        result.monitor_path = select_physical_display(displays, *result.physical_display).monitor_path;
    } else if (mode == HostDisplayMode::ManageVirtual) {
        if (vdd_device.empty()) throw std::runtime_error("Enter the installed virtual adapter's Device instance path.");
        result.vdd_device = vdd_device;
    }
    return result;
}

// Cancel returns nullopt. The dialog does not start capture or change devices.
[[nodiscard]] std::optional<HostDisplaySelection> show_host_display_panel(
    std::optional<std::uint32_t> initial_display, bool manage_vdd,
    const std::wstring& vdd_device, bool clipboard_history);

} // namespace remoe
