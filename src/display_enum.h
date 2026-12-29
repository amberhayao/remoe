#pragma once

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace remoe {

// One display output, reported in the order --output indexes into, and carrying
// the Win32 device name (\\.\DISPLAYn) that a GDI capture can look up.
//
// Why this exists
// ---------------
// The two capture backends used to disagree about what an --output index means:
//
//   * DesktopCapture (DD) walks DXGI, EnumAdapters1 -> EnumOutputs.
//   * GdiCapture walks EnumDisplayMonitors, which is a different list in a
//     different order. On this machine the two disagree at index 0 and 1, so a
//     GDI host started with the index printed by --list-displays captured the
//     wrong monitor - the picture and the input coordinate base referred to two
//     different screens, and the mouse mapped onto the wrong place.
//
// Both now resolve an index through this list (DXGI order) and then find the
// matching monitor by device name, so one index means the same screen no matter
// which host is running.
struct DisplayOutput {
    std::string adapter_name;
    std::uint32_t adapter_index = 0;
    std::uint32_t output_index = 0;      // per adapter
    std::uint32_t flat_index = 0;        // position in the whole list = --output
    std::wstring device_name;            // \\.\DISPLAYn, empty when unknown
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool attached = false;
    // Whether a monitor device sits under this output.
    //
    // ★★ This is the observation that tells "the panel is switched off" apart
    // from "the desktop is simply idle" - the two states this project spent a
    // long time treating as indistinguishable. Both produce no new frames and
    // both keep DXGI's `attached` flag set, so the capture API cannot separate
    // them; but switching a panel off takes its EDID away, so the monitor device
    // disappears. Measured 2026-09-27 with the monitor switched off:
    // \\.\DISPLAY1 was still `attached` and PRIMARY at a fallback 1920x1080 with
    // NO monitor under it, while with the panel on the same name carried
    // MONITOR\SAM71DA\....
    //
    // ★ Defaults to true, and stays true when the check cannot be made at all
    // (no user32, unknown device name): "usable" is the safe default, because
    // wrongly counting a display as unusable would start the virtual display on
    // a machine that does not need it.
    bool has_monitor = true;
    bool software_adapter = false;
};

// Every display output the machine currently has, DXGI order. Returns an empty
// vector when DXGI reports nothing at all (never throws).
std::vector<DisplayOutput> enumerate_display_outputs();

// ---- device identity: the only stable name a display has --------------------
//
// ★★ `\\.\DISPLAYnn` and a DXGI output index are BOTH unstable names:
//   * the virtual display takes a fresh `\\.\DISPLAYnn` every time it is enabled
//     (measured 77 -> 85 on this machine), and
//   * an index shifts the moment any output appears or disappears.
// So a client asking to switch which screen is captured must name the screen by
// DEVICE IDENTITY - the adapter instance id `EnumDisplayDevicesW` reports
// (`PCI\VEN_10DE&...`, `Root\Parsec\VDA`, ...) - and the host must re-resolve
// that identity into the CURRENT index every single time. Caching either name
// across a topology change is the bug this pair of functions exists to prevent.
//
// All three return an empty string when the answer is unknown; callers must
// treat that as "cannot do it", never as "use something else".

// `\\.\DISPLAYn` -> a per-SCREEN identity: the monitor instance id when there is
// one (`MONITOR\HEC101F\{...}\0015`), otherwise the device name itself.
//
// ★★ Why NOT the adapter instance id (`display_adapter_instance_id`): an adapter
// has one id for ALL of its outputs. Measured on this machine — `\\.\DISPLAY1`
// and `\\.\DISPLAY2` both report `PCI\VEN_10DE&DEV_2684&SUBSYS_167C10DE&REV_A1`.
// A target picked by adapter id therefore resolves to whichever output is found
// first, every time, and "switch to the other screen" silently means "stay
// here". The monitor layer is the one that is unique per screen.
std::wstring display_target_identity(const std::wstring& device_name);

// A target identity -> the `\\.\DISPLAYn` it is using RIGHT NOW. Re-resolved on
// every call; nothing about this may be cached.
std::wstring display_device_name_for_target(const std::wstring& identity);

// The adapter instance id, kept only as a description/diagnostic. Do NOT use it
// to identify a screen: see the note above.
std::wstring display_adapter_instance_id(const std::wstring& device_name);

// Human-readable adapter description ("Parsec Virtual Display Adapter"), which
// is what a person recognises in a picker. Not for matching - use the instance
// id for that.
std::wstring display_description(const std::wstring& device_name);

// ---- inline implementation of current_display_geometry ----------------------
//
// ★ It lives in the header, as `inline`, on purpose: the DD capture back end
// needs it, and that back end is also linked into a standalone test target that
// does NOT compile display_enum.cpp. Keeping it here links nothing new and needs
// no CMakeLists change.
namespace detail {

// DEVMODEW, declared only as far as the fields we read. ★ The declaration order
// and types must match the Windows header exactly - a mistake shifts every field
// after it and silently returns nonsense.
struct DevModeWPrefix {
    wchar_t dmDeviceName[32];
    std::uint16_t dmSpecVersion;
    std::uint16_t dmDriverVersion;
    std::uint16_t dmSize;
    std::uint16_t dmDriverExtra;
    std::uint32_t dmFields;
    std::int32_t dmPositionX;
    std::int32_t dmPositionY;
    std::uint32_t dmDisplayOrientation;
    std::uint32_t dmDisplayFixedOutput;
    std::int16_t dmColor;
    std::int16_t dmDuplex;
    std::int16_t dmYResolution;
    std::int16_t dmTTOption;
    std::int16_t dmCollate;
    wchar_t dmFormName[32];
    std::uint16_t dmLogPixels;
    std::uint32_t dmBitsPerPel;
    std::uint32_t dmPelsWidth;
    std::uint32_t dmPelsHeight;
    std::uint32_t dmDisplayFlags;
    std::uint32_t dmDisplayFrequency;
    std::uint8_t tail[256];
};

using EnumDisplaySettingsFn = BOOL(WINAPI*)(LPCWSTR, DWORD, DevModeWPrefix*);

inline EnumDisplaySettingsFn enum_display_settings() {
    static const EnumDisplaySettingsFn fn = [] () -> EnumDisplaySettingsFn {
        HMODULE module = GetModuleHandleW(L"user32.dll");
        if (!module) module = LoadLibraryW(L"user32.dll");
        if (!module) return nullptr;
        return reinterpret_cast<EnumDisplaySettingsFn>(
            GetProcAddress(module, "EnumDisplaySettingsW"));
    }();
    return fn;
}

// ENUM_CURRENT_SETTINGS from wingdi.h, spelled out to avoid the include.
inline constexpr DWORD kEnumCurrentSettings = 0xFFFFFFFFu;

} // namespace detail

// The CURRENT desktop geometry of a Win32 display device (\\.\DISPLAYn).
//
// ★★ Why this exists: `IDXGIOutput::GetDesc` is read once when a duplication is
// created, and DXGI does not necessarily refresh it when the output's MODE
// changes (a pure resolution change does not invalidate the duplication). The
// DD back end therefore kept reporting the size it saw at creation - measured
// 2026-09-27: the desktop had gone back to 1920x1080 while the host still
// announced and encoded 3440x1440, so the phone stretched a 16:9 picture into a
// 21:9 box and the touch coordinates landed in the wrong place. Both symptoms
// came from that one stale number.
//
// This asks Windows directly (EnumDisplaySettingsW), which is the same source
// the GDI back end has used since 0.7.3 - the DD back end simply never got it.
// Returns false when the question cannot be asked; callers must then KEEP what
// they had rather than guess.
bool current_display_geometry(const std::wstring& device_name, std::int32_t& left,
                              std::int32_t& top, std::uint32_t& width,
                              std::uint32_t& height);

// The output at `output_index` in DXGI order, or nullptr when out of range.
const DisplayOutput* find_display_output(const std::vector<DisplayOutput>& outputs,
                                         std::uint32_t output_index);

inline bool current_display_geometry(const std::wstring& device_name,
                                       std::int32_t& left, std::int32_t& top,
                                       std::uint32_t& width, std::uint32_t& height) {
    const detail::EnumDisplaySettingsFn fn = detail::enum_display_settings();
    if (!fn || device_name.empty()) return false;
    detail::DevModeWPrefix mode{};
    mode.dmSize = static_cast<std::uint16_t>(
        offsetof(detail::DevModeWPrefix, tail) + sizeof(detail::DevModeWPrefix::tail));
    if (fn(device_name.c_str(), detail::kEnumCurrentSettings, &mode) == FALSE) return false;
    if (mode.dmPelsWidth == 0 || mode.dmPelsHeight == 0) return false;
    left = mode.dmPositionX;
    top = mode.dmPositionY;
    width = mode.dmPelsWidth;
    height = mode.dmPelsHeight;
    return true;
}

// ---- enumerate_device_modes: what may a client ask this display for? ---------
//
// Every mode the device reports, de-duplicated by pixel size and ordered
// smallest first. Empty when the name is unknown or the question cannot be
// asked.
//
// ★ Why the client is given a list instead of typing a size: a mode request is
// only accepted when it exactly names a mode the driver already offers (the
// nine-rejections note on set_display_geometry below is what happens
// otherwise). A free-form "1920x1080" box would therefore do nothing for most
// inputs and look like a broken feature. This list is the driver's own, so
// every entry is one Windows will accept.
inline std::vector<std::pair<std::uint32_t, std::uint32_t>> enumerate_device_modes(
    const std::wstring& device_name) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> modes;
    const detail::EnumDisplaySettingsFn fn = detail::enum_display_settings();
    if (!fn || device_name.empty()) return modes;
    for (DWORD index = 0;; ++index) {
        detail::DevModeWPrefix mode{};
        mode.dmSize = static_cast<std::uint16_t>(
            offsetof(detail::DevModeWPrefix, tail) + sizeof(detail::DevModeWPrefix::tail));
        if (fn(device_name.c_str(), index, &mode) == FALSE) break;
        if (mode.dmPelsWidth == 0 || mode.dmPelsHeight == 0) continue;
        const std::pair<std::uint32_t, std::uint32_t> entry{mode.dmPelsWidth,
                                                            mode.dmPelsHeight};
        if (std::find(modes.begin(), modes.end(), entry) == modes.end()) {
            modes.push_back(entry);
        }
    }
    std::sort(modes.begin(), modes.end(), [](const auto& lhs, const auto& rhs) {
        return static_cast<std::uint64_t>(lhs.first) * lhs.second <
               static_cast<std::uint64_t>(rhs.first) * rhs.second;
    });
    return modes;
}

// ---- set_display_geometry: change ONE display's mode, in place --------------
//
// Asks Windows to switch the given device to width x height (at refresh_hz when
// it is non-zero), the same thing the Settings app does when the user picks a
// resolution for a single monitor. It touches ONE display and leaves the rest of
// the desktop alone - no topology call, no device restart.
//
// ★ Why this exists (2026-09-27): a freshly enabled virtual display comes up in
// whatever mode the driver/EDID/registry happens to name - measured on this
// machine at 1920x1080, so the desktop was 16:9 while the stream announced the
// 21:9 size of the panel it replaced, and the phone rendered a stretched
// picture. The user fixed it by hand in Windows Settings and everything lined
// up. That manual step is this function.
//
// ★ CDS_UPDATEREGISTRY, not just CDS_..., on purpose: the mode is written to the
// registry so Windows restores THIS mode next time the same monitor appears.
// That is also what stops the resolution wandering between sessions - a mode set
// without the registry flag is forgotten, and the next enable comes up in
// whatever was remembered before.
//
// Returns true only when Windows reports DISP_CHANGE_SUCCESSFUL. Callers must
// treat false as "leave it alone", never as "try something else".
inline bool set_display_geometry(const std::wstring& device_name, std::uint32_t width,
                                 std::uint32_t height, std::uint32_t refresh_hz) {
    using ChangeDisplaySettingsExFn = LONG(WINAPI*)(LPCWSTR, detail::DevModeWPrefix*, HWND,
                                                    DWORD, void*);
    static const ChangeDisplaySettingsExFn change = [] () -> ChangeDisplaySettingsExFn {
        HMODULE module = GetModuleHandleW(L"user32.dll");
        if (!module) module = LoadLibraryW(L"user32.dll");
        if (!module) return nullptr;
        return reinterpret_cast<ChangeDisplaySettingsExFn>(
            GetProcAddress(module, "ChangeDisplaySettingsExW"));
    }();
    const detail::EnumDisplaySettingsFn enumerate = detail::enum_display_settings();
    if (!change || !enumerate) return false;
    if (device_name.empty() || width == 0 || height == 0) return false;
    if (device_name.rfind(L"\\\\.\\", 0) != 0) return false;   // must be \\.\DISPLAYn

    constexpr DWORD kCdsUpdaterRegistry = 0x00000001u;
    constexpr LONG kDispChangeSuccessful = 0;

    // ★★★ Ask the device for its own modes and hand one of THOSE back verbatim.
    //
    // The first version of this built a DEVMODEW by hand with only
    // DM_PELSWIDTH | DM_PELSHEIGHT (| DM_DISPLAYFREQUENCY) set, and every single
    // call was rejected - measured 2026-09-27, nine attempts in a row, each one
    // "mode request REJECTED" on a freshly created virtual display. A DEVMODEW
    // has fields a driver expects to be filled for the mode to match (bit depth
    // among them), and a partially filled one simply does not describe a mode.
    // Taking the structure straight out of EnumDisplaySettings removes the whole
    // class of problem: whatever Windows reports as a mode is by construction a
    // mode it will accept.
    detail::DevModeWPrefix best{};
    bool found = false;
    for (DWORD index = 0;; ++index) {
        detail::DevModeWPrefix mode{};
        mode.dmSize = static_cast<std::uint16_t>(
            offsetof(detail::DevModeWPrefix, tail) + sizeof(detail::DevModeWPrefix::tail));
        if (enumerate(device_name.c_str(), index, &mode) == FALSE) break;
        if (mode.dmPelsWidth != width || mode.dmPelsHeight != height) continue;
        // ★ Prefer an exact refresh-rate match when one was asked for, but never
        // refuse a size just because the rate is missing: the caller passing 0
        // means "any rate this panel offers".
        if (!found || (refresh_hz != 0 && mode.dmDisplayFrequency == refresh_hz)) {
            best = mode;
            found = true;
        }
        if (refresh_hz != 0 && mode.dmDisplayFrequency == refresh_hz) break;
    }
    if (!found) return false;

    return change(device_name.c_str(), &best, nullptr, kCdsUpdaterRegistry, nullptr) ==
           kDispChangeSuccessful;
}


} // namespace remoe
