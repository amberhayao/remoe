#include "display_enum.h"

// IDXGIOutput6 / DXGI_OUTPUT_DESC1 live in dxgi1_6.h, not dxgi1_2.h. The
// description carries the monitor's device name (\\.\DISPLAYn), which is what
// lets a GDI capture find the same screen by name.
#include <cstddef>
#include <cwctype>

#include <dxgi1_6.h>
#include <wrl/client.h>

namespace remoe {
namespace {

// EnumDisplayDevicesW lives in user32, which this translation unit does not
// link against - and adding it in CMakeLists.txt would force a full configure,
// which the sandbox cannot run, so it would cost a manual build.cmd. user32 is
// loaded in any process with a window station, so resolving the one function
// through GetProcAddress keeps this change to a .cpp and links nothing new.
using EnumDisplayDevicesFn = BOOL(WINAPI*)(LPCWSTR, DWORD, PDISPLAY_DEVICEW, DWORD);

EnumDisplayDevicesFn enum_display_devices() {
    static const EnumDisplayDevicesFn fn = [] () -> EnumDisplayDevicesFn {
        HMODULE module = GetModuleHandleW(L"user32.dll");
        if (!module) module = LoadLibraryW(L"user32.dll");
        if (!module) return nullptr;
        return reinterpret_cast<EnumDisplayDevicesFn>(
            GetProcAddress(module, "EnumDisplayDevicesW"));
    }();
    return fn;
}

// True when a monitor device sits under the output. Returns true (the safe
// answer) whenever the question cannot be asked. See DisplayOutput::has_monitor.
bool output_has_monitor_device(const std::wstring& device_name) {
    const EnumDisplayDevicesFn fn = enum_display_devices();
    if (!fn || device_name.empty()) return true;
    DISPLAY_DEVICEW monitor{};
    monitor.cb = sizeof(monitor);
    return fn(device_name.c_str(), 0, &monitor, 0) != FALSE;
}

// Case-insensitive compare for device ids. Windows is inconsistent about the
// case of the `Root\...` prefix between APIs, so an exact compare would make a
// perfectly valid id fail to resolve for no visible reason.
bool same_device_id(const std::wstring& lhs, const std::wstring& rhs) {
    if (lhs.size() != rhs.size()) return false;
    for (std::size_t index = 0; index < lhs.size(); ++index) {
        if (std::towlower(lhs[index]) != std::towlower(rhs[index])) return false;
    }
    return true;
}

// Walks the adapter list once, handing each (DeviceName, DeviceID, DeviceString)
// to the caller. Returns as soon as the callback says it is done.
template <typename Visitor>
void for_each_adapter(Visitor visit) {
    const EnumDisplayDevicesFn fn = enum_display_devices();
    if (!fn) return;
    for (DWORD index = 0;; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        // ★ nullptr = "the adapters", as opposed to a monitor under a device.
        if (fn(nullptr, index, &device, 0) == FALSE) break;
        if (visit(device, index)) return;
    }
}

} // namespace


std::wstring display_adapter_instance_id(const std::wstring& device_name) {
    std::wstring found;
    if (device_name.empty()) return found;
    for_each_adapter([&](const DISPLAY_DEVICEW& device, DWORD) {
        if (device_name == device.DeviceName) {
            found = device.DeviceID;
            return true;
        }
        return false;
    });
    return found;
}

std::wstring display_target_identity(const std::wstring& device_name) {
    std::wstring identity;
    if (device_name.empty()) return identity;
    // ★ The MONITOR under this output is what is unique per screen. Ask for it
    // first; an output with no monitor device (a dead panel, an unstarted
    // software adapter) has none, so fall back to the device name - which is
    // stable for as long as the topology is, and the list is re-reported
    // whenever the topology changes.
    const EnumDisplayDevicesFn fn = enum_display_devices();
    if (fn) {
        DISPLAY_DEVICEW monitor{};
        monitor.cb = sizeof(monitor);
        if (fn(device_name.c_str(), 0, &monitor, 0) != FALSE && monitor.DeviceID[0] != L'\0') {
            identity = monitor.DeviceID;
        }
    }
    if (identity.empty()) identity = device_name;
    return identity;
}

std::wstring display_device_name_for_target(const std::wstring& identity) {
    std::wstring found;
    if (identity.empty()) return found;
    // ★ Resolved fresh on every call: the identity is the stable half, the
    // `\\.\DISPLAYnn` is the half that moves.
    const auto outputs = enumerate_display_outputs();
    for (const auto& output : outputs) {
        if (output.device_name.empty()) continue;
        if (same_device_id(display_target_identity(output.device_name), identity)) {
            return output.device_name;
        }
    }
    // Accept a raw device name too (and anything else a client may echo back).
    for (const auto& output : outputs) {
        if (!output.device_name.empty() && same_device_id(output.device_name, identity)) {
            return output.device_name;
        }
    }
    return found;
}

std::wstring display_description(const std::wstring& device_name) {
    std::wstring found;
    if (device_name.empty()) return found;
    for_each_adapter([&](const DISPLAY_DEVICEW& device, DWORD) {
        if (device_name == device.DeviceName) {
            found = device.DeviceString;
            return true;
        }
        return false;
    });
    return found;
}


std::vector<DisplayOutput> enumerate_display_outputs() {
    std::vector<DisplayOutput> outputs;

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return outputs;
    }

    std::uint32_t flat = 0;
    for (UINT adapter_index = 0;; ++adapter_index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(adapter_index, &adapter) != S_OK || !adapter) break;

        DXGI_ADAPTER_DESC1 adapter_description{};
        const bool have_adapter_description =
            SUCCEEDED(adapter->GetDesc1(&adapter_description));
        const bool software =
            have_adapter_description &&
            (adapter_description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;

        std::string adapter_name;
        if (have_adapter_description) {
            char narrow[128]{};
            WideCharToMultiByte(CP_UTF8, 0, adapter_description.Description, -1, narrow,
                                sizeof(narrow), nullptr, nullptr);
            adapter_name = narrow;
        }

        for (UINT local_output = 0;; ++local_output) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(local_output, &output) != S_OK || !output) break;

            DisplayOutput entry;
            entry.adapter_name = adapter_name;
            entry.adapter_index = adapter_index;
            entry.output_index = local_output;
            entry.flat_index = flat++;
            entry.software_adapter = software;

            // GetDesc1 carries DeviceName (\\.\DISPLAYn), which GetDesc does not.
            DXGI_OUTPUT_DESC1 description{};
            Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
            Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
            if (SUCCEEDED(output.As(&output6)) && output6 &&
                SUCCEEDED(output6->GetDesc1(&description))) {
                entry.device_name = description.DeviceName;
                entry.attached = description.AttachedToDesktop != FALSE;
                entry.left = description.DesktopCoordinates.left;
                entry.top = description.DesktopCoordinates.top;
                entry.width = static_cast<std::uint32_t>(description.DesktopCoordinates.right -
                                                         description.DesktopCoordinates.left);
                entry.height = static_cast<std::uint32_t>(description.DesktopCoordinates.bottom -
                                                          description.DesktopCoordinates.top);
            } else if (SUCCEEDED(output.As(&output1)) && output1) {
                DXGI_OUTPUT_DESC fallback{};
                if (SUCCEEDED(output1->GetDesc(&fallback))) {
                    entry.device_name = fallback.DeviceName;
                    entry.attached = fallback.AttachedToDesktop != FALSE;
                    entry.left = fallback.DesktopCoordinates.left;
                    entry.top = fallback.DesktopCoordinates.top;
                    entry.width = static_cast<std::uint32_t>(fallback.DesktopCoordinates.right -
                                                             fallback.DesktopCoordinates.left);
                    entry.height = static_cast<std::uint32_t>(fallback.DesktopCoordinates.bottom -
                                                              fallback.DesktopCoordinates.top);
                }
            }

            entry.has_monitor = output_has_monitor_device(entry.device_name);
            outputs.push_back(std::move(entry));
        }
    }
    return outputs;
}

const DisplayOutput* find_display_output(const std::vector<DisplayOutput>& outputs,
                                         std::uint32_t output_index) {
    for (const auto& output : outputs) {
        if (output.flat_index == output_index) return &output;
    }
    return nullptr;
}

} // namespace remoe
