/*
 * Desktop-environment snapshot/restore for the RDP unlock path.
 *
 * See desktop_environment.h for why this exists. Two independent pieces:
 *
 *   displays - via EnumDisplaySettingsW + set_display_geometry (display_enum.h), so the
 *              DEVMODEW handed back is one Windows itself reported and will accept.
 *   audio    - via the undocumented-but-universally-used IPolicyConfig
 *              (CLSID_PolicyConfigClient) SetDefaultEndpoint, because Windows exposes no
 *              public API for "make this the default playback device".
 *
 * ★ Both halves are best-effort by design: an unlock that fails because the audio endpoint
 *   could not be restored would be far worse than an unlock with the wrong speaker selected.
 */

#include "desktop_environment.h"

#include "display_enum.h"

#include <Windows.h>
#include <mmdeviceapi.h>
#include <propidl.h>

#include <algorithm>
#include <string>
#include <vector>

namespace remoe {
namespace {

// ---- audio: IPolicyConfig ---------------------------------------------------
//
// Windows has never shipped a public API for changing the default audio endpoint; the
// Settings app uses the same undocumented COM interface everyone else does. The vtable
// layout below is the one that has been stable since Windows 7 and is what every open
// implementation (including .NET's NAudio, Chromium, and OBS) relies on.
//
// ★ Only SetDefaultEndpoint is called. The other entries exist so the vtable offsets line up
//   and are declared as placeholder pointers - calling any of them is not intended.
constexpr GUID kPolicyConfigClient = {
    0x870af99c, 0x172d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

// ★ eConsole / eMultimedia / eCommunications and the ERole enum come from mmdeviceapi.h
//   (already included above) - do NOT redeclare them here. The first version did, and the
//   redeclared enum shadowed the real one, so GetDefaultAudioEndpoint() rejected the argument
//   (C2664 on this machine). PolicyConfig's SetDefaultEndpoint takes the same ERole, so the
//   vtable below simply uses the system type.

struct IPolicyConfigVtbl {
    // IUnknown
    HRESULT(STDMETHODCALLTYPE* QueryInterface)(void*, const IID&, void**);
    ULONG(STDMETHODCALLTYPE* AddRef)(void*);
    ULONG(STDMETHODCALLTYPE* Release)(void*);
    // Undocumented members, in vtable order.
    HRESULT(STDMETHODCALLTYPE* GetMixFormat)(void*, LPCWSTR, void**);
    HRESULT(STDMETHODCALLTYPE* GetDeviceFormat)(void*, LPCWSTR, INT, void**);
    HRESULT(STDMETHODCALLTYPE* ResetDeviceFormat)(void*, LPCWSTR);
    HRESULT(STDMETHODCALLTYPE* SetDeviceFormat)(void*, LPCWSTR, void*, void*);
    HRESULT(STDMETHODCALLTYPE* GetProcessingPeriod)(void*, LPCWSTR, INT, void*, void*);
    HRESULT(STDMETHODCALLTYPE* SetProcessingPeriod)(void*, LPCWSTR, void*);
    HRESULT(STDMETHODCALLTYPE* GetShareMode)(void*, LPCWSTR, void*);
    HRESULT(STDMETHODCALLTYPE* SetShareMode)(void*, LPCWSTR, void*);
    HRESULT(STDMETHODCALLTYPE* GetPropertyValue)(void*, LPCWSTR, const PROPERTYKEY&, PROPVARIANT*);
    HRESULT(STDMETHODCALLTYPE* SetPropertyValue)(void*, LPCWSTR, const PROPERTYKEY&, PROPVARIANT*);
    HRESULT(STDMETHODCALLTYPE* SetDefaultEndpoint)(void*, LPCWSTR, ERole);
    HRESULT(STDMETHODCALLTYPE* SetEndpointVisibility)(void*, LPCWSTR, INT);
};

struct IPolicyConfig {
    IPolicyConfigVtbl* vtbl;
};

// UTF-8 <-> UTF-16 helpers, kept local so this file does not depend on main.cpp's helpers.
std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(),
                        length);
    return wide;
}

std::string narrow(const wchar_t* text) {
    if (!text || !*text) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};
    std::string out(static_cast<std::size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), length - 1, nullptr, nullptr);
    return out;
}

// The default playback endpoint's stable id ("{0.0.0.00000000}.{guid}"). Empty on failure.
std::string query_default_playback_endpoint() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(com);

    std::string result;
    IMMDeviceEnumerator* enumerator = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&enumerator)))) {
        IMMDevice* device = nullptr;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(device->GetId(&id)) && id) {
                result = narrow(id);
                CoTaskMemFree(id);
            }
            device->Release();
        }
        enumerator->Release();
    }
    if (uninit) CoUninitialize();
    return result;
}

// Switches all three roles to `endpoint_id`. All three because Windows keeps a separate
// default per role, and a session that only fixes eConsole still has media going elsewhere.
bool set_default_audio_endpoint(const std::string& endpoint_id) {
    const std::wstring wide_id = widen(endpoint_id);
    if (wide_id.empty()) return false;

    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(com);

    bool ok = false;
    IPolicyConfig* policy = nullptr;
    if (SUCCEEDED(CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&policy)))) {
        if (policy && policy->vtbl && policy->vtbl->SetDefaultEndpoint) {
            const HRESULT hr1 = policy->vtbl->SetDefaultEndpoint(policy, wide_id.c_str(), eConsole);
            const HRESULT hr2 =
                policy->vtbl->SetDefaultEndpoint(policy, wide_id.c_str(), eMultimedia);
            const HRESULT hr3 =
                policy->vtbl->SetDefaultEndpoint(policy, wide_id.c_str(), eCommunications);
            ok = SUCCEEDED(hr1) || SUCCEEDED(hr2) || SUCCEEDED(hr3);
        }
        if (policy && policy->vtbl && policy->vtbl->Release) policy->vtbl->Release(policy);
    }
    if (uninit) CoUninitialize();
    return ok;
}

}  // namespace

std::string describe_display_mode(const DisplayModeSnapshot& mode) {
    if (!mode.captured) return "unknown";
    std::string text = std::to_string(mode.width) + "x" + std::to_string(mode.height);
    if (mode.refresh_hz) text += "@" + std::to_string(mode.refresh_hz);
    return text;
}

DesktopEnvironmentSnapshot capture_desktop_environment() {
    DesktopEnvironmentSnapshot snapshot;

    // Every display Windows currently lists. display_enum.h already knows how to do this
    // correctly for this project - reuse it rather than re-deriving the DEVMODEW layout.
    //
    // ★ DisplayOutput already carries the live width/height, so no second enumeration is
    //   needed. `attached` is not required here: a display that is listed with a size is one
    //   the user can be looking at, which is what we want to put back.
    for (const auto& output : enumerate_display_outputs()) {
        if (output.device_name.empty()) continue;
        DisplayModeSnapshot mode;
        mode.device_name = output.device_name;
        mode.width = output.width;
        mode.height = output.height;
        // Refresh rate is not part of DisplayOutput; 0 means "keep whatever the device
        // picks at this size", which set_display_geometry treats as "do not ask for a
        // specific rate". The reported symptom was a wrong SIZE, not a wrong rate, so this
        // is enough - and asking for a rate the device no longer lists would be rejected.
        mode.refresh_hz = 0;
        mode.captured = mode.width != 0 && mode.height != 0;
        snapshot.displays.push_back(std::move(mode));
    }

    snapshot.default_audio_endpoint = query_default_playback_endpoint();
    snapshot.audio_captured = !snapshot.default_audio_endpoint.empty();
    return snapshot;
}

std::string restore_desktop_environment(const DesktopEnvironmentSnapshot& snapshot,
                                        bool& changed) {
    changed = false;
    std::string log;

    // ---- displays ----
    //
    // Look the device up by the CURRENT topology instead of trusting a cached size: after
    // tscon the display set can differ (the RDP virtual adapter disappears, the real one
    // reappears), and display indices are not stable.
    const std::vector<DisplayOutput> current = enumerate_display_outputs();
    for (const auto& wanted : snapshot.displays) {
        if (!wanted.captured) continue;

        const DisplayOutput* now = nullptr;
        for (const auto& candidate : current) {
            if (candidate.device_name == wanted.device_name) {
                now = &candidate;
                break;
            }
        }
        if (!now) {
            log += "display-restore: " + narrow(wanted.device_name.c_str()) +
                   " is gone, skipped; ";
            continue;
        }
        if (now->width == wanted.width && now->height == wanted.height) {
            continue;   // already correct - do not touch it
        }

        const bool ok = set_display_geometry(wanted.device_name, wanted.width, wanted.height,
                                             wanted.refresh_hz);
        log += "display-restore: " + narrow(wanted.device_name.c_str()) + " " +
               std::to_string(now->width) + "x" + std::to_string(now->height) + " -> " +
               describe_display_mode(wanted) + (ok ? " ok; " : " FAILED; ");
        if (ok) changed = true;
    }

    // ---- audio ----
    if (snapshot.audio_captured) {
        const std::string current = query_default_playback_endpoint();
        if (current != snapshot.default_audio_endpoint) {
            const bool ok = set_default_audio_endpoint(snapshot.default_audio_endpoint);
            log += std::string("audio-restore: ") + (ok ? "ok" : "FAILED") +
                   " (was " + (current.empty() ? "unknown" : current) + "); ";
            if (ok) changed = true;
        }
    }

    if (log.empty()) log = "display/audio already correct, nothing to restore";
    return log;
}

}  // namespace remoe
