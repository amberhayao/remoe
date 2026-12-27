#include "physical_display.h"

#include <initguid.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <devpkey.h>
#include <cfg.h>
#include <setupapi.h>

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

namespace {

struct DeviceInfoSet {
    HDEVINFO handle;
    ~DeviceInfoSet() { if (handle != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(handle); }
};

std::optional<DEVINST> find_virtual_adapter(const std::wstring& instance) {
    if (!virtual_display_instance(instance)) return std::nullopt;
    DEVINST device{};
    if (CM_Locate_DevNodeW(&device, const_cast<wchar_t*>(instance.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return std::nullopt;
    DEVPROPTYPE type{};
    GUID device_class{};
    ULONG size = sizeof(device_class);
    if (CM_Get_DevNode_PropertyW(device, &DEVPKEY_Device_ClassGuid, &type,
            reinterpret_cast<BYTE*>(&device_class), &size, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_GUID || device_class != GUID_DEVCLASS_DISPLAY) return std::nullopt;
    // The disabled adapter has no active CCD path yet. Require a software
    // UMDF display devnode before enabling it; CCD must independently confirm
    // the indirect-wired path before we can change modes or select it.
    wchar_t service[128]{};
    size = sizeof(service) - sizeof(wchar_t);
    if (CM_Get_DevNode_PropertyW(device, &DEVPKEY_Device_Service, &type,
            reinterpret_cast<BYTE*>(service), &size, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_STRING || !display_detail::same_display_name(service, L"WUDFRd")) return std::nullopt;
    return device;
}

bool adapter_matches(const wchar_t* interface_path, const std::wstring& instance) {
    DeviceInfoSet devices{SetupDiCreateDeviceInfoList(nullptr, nullptr)};
    if (devices.handle == INVALID_HANDLE_VALUE) return false;
    SP_DEVICE_INTERFACE_DATA interface_data{};
    interface_data.cbSize = sizeof(interface_data);
    if (!SetupDiOpenDeviceInterfaceW(devices.handle, interface_path, 0, &interface_data)) return false;
    DWORD size = 0;
    SetupDiGetDeviceInterfaceDetailW(devices.handle, &interface_data, nullptr, 0, &size, nullptr);
    if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) return false;
    std::vector<std::uint8_t> storage(size);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
    detail->cbSize = sizeof(*detail);
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    if (!SetupDiGetDeviceInterfaceDetailW(devices.handle, &interface_data, detail, size, nullptr, &device)) return false;
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    return CM_Get_Device_IDW(device.DevInst, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS &&
        display_detail::same_display_name(id, instance.c_str());
}

} // namespace

bool virtual_display_instance(std::wstring_view instance) {
    const auto separator = instance.find(L'\\');
    if (separator == std::wstring_view::npos || instance.size() >= MAX_DEVICE_ID_LEN) return false;
    const auto second = instance.find(L'\\', separator + 1);
    return second != std::wstring_view::npos && second > separator + 1 && second + 1 < instance.size() &&
        instance.find(L'\\', second + 1) == std::wstring_view::npos &&
        ((separator == 4 && CompareStringOrdinal(instance.data(), 4, L"ROOT", 4, TRUE) == CSTR_EQUAL) ||
         (separator == 3 && CompareStringOrdinal(instance.data(), 3, L"SWD", 3, TRUE) == CSTR_EQUAL));
}

bool virtual_display_manageable(const std::wstring& instance) {
    const auto device = find_virtual_adapter(instance);
    ULONG status = 0, problem = 0;
    if (!device || CM_Get_DevNode_Status(&status, &problem, *device, 0) != CR_SUCCESS) return false;
    if (!(status & DN_STARTED)) return problem == CM_PROB_DISABLED;
    try { return find_virtual_display(instance).has_value(); }
    catch (const std::exception&) { return false; }
}

bool enable_virtual_display(const std::wstring& instance, bool& changed) {
    changed = false;
    const auto device = find_virtual_adapter(instance);
    if (!device) return false;
    ULONG status = 0, problem = 0;
    if (CM_Get_DevNode_Status(&status, &problem, *device, 0) != CR_SUCCESS) return false;
    if (status & DN_STARTED) return true;
    changed = problem == CM_PROB_DISABLED && CM_Enable_DevNode(*device, 0) == CR_SUCCESS;
    return changed;
}

bool disable_virtual_display(const std::wstring& instance) {
    const auto device = find_virtual_adapter(instance);
    return device && CM_Disable_DevNode(*device, 0) == CR_SUCCESS;
}

std::optional<PhysicalDisplay> find_virtual_display(const std::wstring& instance) {
    if (instance.empty()) return std::nullopt;
    // A monitor on a similarly named adapter is not proof of ownership.
    const auto paths = query_active_display_paths();
    for (const auto& path : paths) {
        if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || !path.targetInfo.targetAvailable ||
            path.targetInfo.outputTechnology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED) continue;
        DISPLAYCONFIG_ADAPTER_NAME adapter{};
        adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), path.targetInfo.adapterId, 0};
        if (DisplayConfigGetDeviceInfo(&adapter.header) != ERROR_SUCCESS ||
            !adapter_matches(adapter.adapterDevicePath, instance)) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target), path.targetInfo.adapterId, path.targetInfo.id};
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS && target.monitorDevicePath[0] &&
            DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS && source.viewGdiDeviceName[0]) {
            // Never resize a cloned source: changing its mode can affect a
            // second monitor even if our own target was correctly identified.
            for (const auto& other : paths) {
                if (&other == &path) continue;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
                name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), other.sourceInfo.adapterId, other.sourceInfo.id};
                if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
                    display_detail::same_display_name(source.viewGdiDeviceName, name.viewGdiDeviceName)) return std::nullopt;
            }
            return PhysicalDisplay{target.monitorDevicePath, source.viewGdiDeviceName, target.monitorFriendlyDeviceName};
        }
    }
    return std::nullopt;
}

std::wstring resolve_virtual_display_source(const std::wstring& monitor_path, const std::wstring& instance) {
    const auto display = find_virtual_display(instance);
    if (!display || !display_detail::same_display_name(display->monitor_path.c_str(), monitor_path.c_str()))
        throw std::runtime_error("selected virtual display is no longer active");
    return display->source_name;
}

} // namespace remoe
