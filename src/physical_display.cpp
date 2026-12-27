#include "physical_display.h"

#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace remoe {
namespace {

std::runtime_error display_config_error(const char* function, LONG result) {
    return std::runtime_error(std::string(function) + " failed querying active displays (Win32 error " +
                              std::to_string(result) + ")");
}

std::vector<DISPLAYCONFIG_PATH_INFO> query_active_display_paths() {
    // A monitor can appear/disappear between the sizing and data calls.
    for (int attempt = 0; attempt < 4; ++attempt) {
        UINT32 path_count = 0, mode_count = 0;
        LONG result = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
        if (result == ERROR_INSUFFICIENT_BUFFER) continue;
        if (result != ERROR_SUCCESS) throw display_config_error("GetDisplayConfigBufferSizes", result);
        if (path_count == 0) return {};
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                    &mode_count, modes.data(), nullptr);
        if (result == ERROR_INSUFFICIENT_BUFFER) continue;
        if (result != ERROR_SUCCESS) throw display_config_error("QueryDisplayConfig", result);
        paths.resize(path_count);
        return paths;
    }
    throw std::runtime_error("display topology changed repeatedly; try listing displays again");
}

} // namespace

bool display_detail::is_active_physical_path(const DISPLAYCONFIG_PATH_INFO& path) noexcept {
    if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || !path.targetInfo.targetAvailable) return false;
    // A positive list excludes software/virtual, Miracast and unidentified
    // targets. The legacy --output selector remains available for those.
    switch (path.targetInfo.outputTechnology) {
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HD15:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SVIDEO:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_COMPOSITE_VIDEO:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_COMPONENT_VIDEO:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_D_JPN:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SDI:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EXTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SDTVDONGLE:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL:
        return true;
    default:
        return false;
    }
}

bool display_detail::same_display_name(const wchar_t* a, const wchar_t* b) noexcept {
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

void display_detail::normalize_physical_displays(std::vector<PhysicalDisplay>& displays) {
    std::erase_if(displays, [](const auto& d) { return d.monitor_path.empty() || d.source_name.empty(); });
    std::sort(displays.begin(), displays.end(), [](const auto& a, const auto& b) {
        const int order = CompareStringOrdinal(a.monitor_path.c_str(), -1, b.monitor_path.c_str(), -1, TRUE);
        if (order != CSTR_EQUAL) return order == CSTR_LESS_THAN;
        return a.source_name < b.source_name;
    });
    const auto last = std::unique(displays.begin(), displays.end(), [](const auto& a, const auto& b) {
        return same_display_name(a.monitor_path.c_str(), b.monitor_path.c_str());
    });
    displays.erase(last, displays.end());
}

std::vector<PhysicalDisplay> enumerate_physical_displays() {
    std::vector<PhysicalDisplay> displays;
    for (const auto& path : query_active_display_paths()) {
        if (!display_detail::is_active_physical_path(path)) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = path.targetInfo.adapterId;
        target.header.id = path.targetInfo.id;
        LONG result = DisplayConfigGetDeviceInfo(&target.header);
        if (result != ERROR_SUCCESS) throw display_config_error("DisplayConfigGetDeviceInfo(target)", result);
        if (target.monitorDevicePath[0] == L'\0') continue;

        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        result = DisplayConfigGetDeviceInfo(&source.header);
        if (result != ERROR_SUCCESS) throw display_config_error("DisplayConfigGetDeviceInfo(source)", result);
        displays.push_back({target.monitorDevicePath, source.viewGdiDeviceName, target.monitorFriendlyDeviceName});
    }
    display_detail::normalize_physical_displays(displays);
    return displays;
}

std::uint32_t parse_physical_display_index(std::string_view value) {
    if (!value.empty()) {
        std::uint32_t index = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, index);
        if (parsed.ec == std::errc{} && parsed.ptr == end) return index;
    }
    throw std::runtime_error("--display requires a nonnegative decimal index from --list-displays");
}

const PhysicalDisplay& select_physical_display(std::span<const PhysicalDisplay> displays, std::uint32_t index) {
    if (index >= displays.size()) {
        throw std::runtime_error("physical display index is out of range; run --list-displays again");
    }
    return displays[index];
}

const PhysicalDisplay& display_detail::find_physical_display(std::span<const PhysicalDisplay> displays,
                                                            const std::wstring& monitor_path) {
    const auto found = std::find_if(displays.begin(), displays.end(), [&](const auto& d) {
        return same_display_name(d.monitor_path.c_str(), monitor_path.c_str());
    });
    if (found == displays.end()) throw std::runtime_error("selected physical display is no longer active");
    return *found;
}

std::wstring resolve_physical_display_source(const std::wstring& monitor_path) {
    const auto displays = enumerate_physical_displays();
    return display_detail::find_physical_display(displays, monitor_path).source_name;
}

} // namespace remoe
