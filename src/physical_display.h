#pragma once

#include <Windows.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {

struct PhysicalDisplay {
    std::wstring monitor_path;
    std::wstring source_name;
    std::wstring friendly_name;
};

// The index is a snapshot of active physical targets, not a DXGI/GDI output index.
[[nodiscard]] std::vector<PhysicalDisplay> enumerate_physical_displays();
[[nodiscard]] std::uint32_t parse_physical_display_index(std::string_view value);
[[nodiscard]] const PhysicalDisplay& select_physical_display(
    std::span<const PhysicalDisplay> displays, std::uint32_t index);

// Resolve again after a reset so output renumbering cannot silently select a
// different panel. A disconnected target is an error, never a fallback.
[[nodiscard]] std::wstring resolve_physical_display_source(const std::wstring& monitor_path);

namespace display_detail {
[[nodiscard]] bool is_active_physical_path(const DISPLAYCONFIG_PATH_INFO& path) noexcept;
[[nodiscard]] bool same_display_name(const wchar_t* a, const wchar_t* b) noexcept;
void normalize_physical_displays(std::vector<PhysicalDisplay>& displays);
[[nodiscard]] const PhysicalDisplay& find_physical_display(
    std::span<const PhysicalDisplay> displays, const std::wstring& monitor_path);
} // namespace display_detail

} // namespace remoe
