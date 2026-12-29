#include "virtual_display.h"

#include "display_enum.h"

#include <Windows.h>
#include <SetupAPI.h>
#include <cfgmgr32.h>
#include <devguid.h>

#include <cwchar>
#include <ostream>
#include <string>

namespace remoe {
namespace {

// Enumerates the display class and reports whether any instance id matches
// `predicate`.
//
// ★ The class GUID must be passed explicitly. An earlier revision called
// SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES|DIGCF_PRESENT),
// which documents null as "use the default" but in practice returned an empty
// set on this machine: every presence check then reported "no display at all",
// so --manage-vdd believed the virtual display was already down and a headless
// desktop was never brought up. Enumerating by GUID_DEVCLASS_DISPLAY is the
// documented form and actually works.
template <typename Predicate>
bool any_display_device(Predicate predicate, bool require_started) {
    HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr,
                                            DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return false;

    SP_DEVINFO_DATA info{};
    info.cbSize = sizeof(info);
    bool found = false;
    for (DWORD index = 0; SetupDiEnumDeviceInfo(devices, index, &info); ++index) {
        if (require_started) {
            ULONG status = 0;
            ULONG problem = 0;
            if (CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) != CR_SUCCESS) {
                continue;
            }
            if ((status & DN_STARTED) == 0) continue;
        }

        wchar_t instance[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(info.DevInst, instance,
                              static_cast<ULONG>(std::size(instance)), 0) != CR_SUCCESS) {
            continue;
        }
        if (predicate(instance)) {
            found = true;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    return found;
}

// Locates the managed virtual display devnode in the display class.
//
// On success `set` and `info` describe it and the CALLER OWNS `set`: it must
// call SetupDiDestroyDeviceInfoList(set). On failure `set` is
// INVALID_HANDLE_VALUE and nothing needs releasing.
//
// ★ The instance id is matched in full (with the same "ends here, or starts a
// further \segment" rule as virtual_display_present) rather than by prefix:
// this machine carries three more software display adapters (Parsec, Oray,
// Meta), and a bare ROOT\DISPLAY\ prefix would match whichever enumerates
// first - which used to make the host believe the virtual display was already
// up, and disable the wrong device.
bool find_virtual_display(HDEVINFO& set, SP_DEVINFO_DATA& info) {
    set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return false;

    info = SP_DEVINFO_DATA{};
    info.cbSize = sizeof(info);
    for (DWORD index = 0; SetupDiEnumDeviceInfo(set, index, &info); ++index) {
        wchar_t instance[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(info.DevInst, instance,
                              static_cast<ULONG>(std::size(instance)), 0) != CR_SUCCESS) {
            continue;
        }
        const std::size_t length = std::wcslen(VirtualDisplayManager::kVirtualDisplayInstance);
        if (_wcsnicmp(instance, VirtualDisplayManager::kVirtualDisplayInstance, length) != 0) {
            continue;
        }
        const wchar_t next = instance[length];
        if (next == L'\0' || next == L'\\') return true;
    }

    SetupDiDestroyDeviceInfoList(set);
    set = INVALID_HANDLE_VALUE;
    return false;
}

// Enables or disables the device through the class installer - the same call
// Device Manager's "Enable device" / "Disable device" makes.
//
// ★ Why this replaced pnputil (all measured on this machine, 2026-09-27):
//
//   * pnputil is a child process, and this runs on the session loop. A pnputil
//     that did not return in time WAS a frozen picture, so the previous version
//     capped it and then TerminateProcess'd it - killing the utility part way
//     through a device transition. The device was found afterwards sitting at
//     problem=22 / CM_PROB_DISABLED with every pnputil call answering
//     1167 ERROR_DEVICE_NOT_CONNECTED, which is the exact state the host spent
//     its time failing to get out of. Nothing here can be killed half-way: the
//     call is synchronous, in process, and returns when the PnP manager is
//     done with the request.
//
//   * pnputil refused to touch that state ("/enable-device ROOT\DISPLAY\0003"
//     -> 1167, in 0.4s), while SetClassInstallParams + CallClassInstaller took
//     the same device from problem=22 to started=True / problem=0 in one step
//     and left pnputil working again afterwards. SetupAPI is the stronger of
//     the two on this machine; there is no reason to keep the weaker one.
//
//   * It also removes three variables the subprocess route introduced for no
//     benefit: the PATH lookup (lpApplicationName was null), the console
//     (CREATE_NO_WINDOW, no inherited handles) and its exit code, which had to
//     be interpreted because stdout is localized.
//
// DICS_FLAG_GLOBAL is deliberate: the default scope applies the change to the
// current hardware profile only, and the intent here is a real device
// start/stop, not a per-profile override.
bool set_device_state(bool enable, std::string& error) {
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA info{};
    if (!find_virtual_display(set, info)) {
        error = "the virtual display was not found in the display class";
        return false;
    }

    SP_PROPCHANGE_PARAMS params{};
    // ★ cbSize is sizeof(SP_CLASSINSTALL_HEADER) - 8 - and NOT the size of the
    // whole SP_PROPCHANGE_PARAMS. Filling in sizeof(params) makes
    // SetupDiSetClassInstallParamsW fail with ERROR_INVALID_USER_BUFFER (1784)
    // while looking like a perfectly reasonable thing to write.
    params.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    params.StateChange = enable ? DICS_ENABLE : DICS_DISABLE;
    params.Scope = DICS_FLAG_GLOBAL;
    params.HwProfile = 0;

    bool ok = false;
    if (!SetupDiSetClassInstallParamsW(
            set, &info, reinterpret_cast<PSP_CLASSINSTALL_HEADER>(&params),
            sizeof(params))) {
        error = "SetupDiSetClassInstallParams failed, Win32 error " +
                std::to_string(GetLastError());
    } else if (!SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &info)) {
        // ERROR_ACCESS_DENIED (5) here just means the process is not elevated;
        // callers check can_manage() first, so anything reaching this line is a
        // real failure and worth naming.
        error = "SetupDiCallClassInstaller failed, Win32 error " +
                std::to_string(GetLastError());
    } else {
        ok = true;
    }

    SetupDiDestroyDeviceInfoList(set);
    return ok;
}

} // namespace

// Diagnostic dump of what SetupAPI reports for the display class. Used by
// --list-displays; kept next to the matching logic so the two stay in step when
// the predicate changes.
void VirtualDisplayManager::dump_devices(std::ostream& out) {
    HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr,
                                            DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) {
        out << "  SetupDiGetClassDevsW failed, Win32 error " << GetLastError() << "\n";
        return;
    }
    SP_DEVINFO_DATA info{};
    info.cbSize = sizeof(info);
    int shown = 0;
    for (DWORD index = 0; SetupDiEnumDeviceInfo(devices, index, &info); ++index) {
        wchar_t instance[MAX_DEVICE_ID_LEN]{};
        const bool have_id =
            CM_Get_Device_IDW(info.DevInst, instance,
                              static_cast<ULONG>(std::size(instance)), 0) == CR_SUCCESS;
        ULONG status = 0;
        ULONG problem = 0;
        const CONFIGRET status_result = CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0);

        char narrow[MAX_DEVICE_ID_LEN]{};
        if (have_id) {
            WideCharToMultiByte(CP_UTF8, 0, instance, -1, narrow, sizeof(narrow), nullptr, nullptr);
        }
        out << "  " << (have_id ? narrow : "(no id)") << "  started="
            << ((status_result == CR_SUCCESS && (status & DN_STARTED)) ? "yes" : "no")
            << "  status_query=" << (status_result == CR_SUCCESS ? "ok" : "failed")
            << "  problem=" << problem << "\n";
        ++shown;
    }
    SetupDiDestroyDeviceInfoList(devices);
    if (shown == 0) out << "  (no display-class devices seen)\n";
}

std::uint32_t VirtualDisplayManager::usable_display_count() {
    // ★ Count outputs a person could actually look at: attached AND carrying a
    // monitor device. See the header for the two earlier definitions this
    // replaces - both of them counted a screen that was not there.
    //
    // enumerate_display_outputs() never throws and returns an empty vector when
    // DXGI reports nothing.
    std::uint32_t count = 0;
    for (const auto& output : enumerate_display_outputs()) {
        if (output.attached && output.has_monitor) ++count;
    }
    return count;
}

bool VirtualDisplayManager::virtual_display_present() {
    // Match the managed instance, not "any ROOT\DISPLAY\ device".
    //
    // A bare prefix match on ROOT\DISPLAY\ was wrong on machines that carry
    // several software display adapters (Parsec / Oray / Meta all install one,
    // and this machine currently enumerates ROOT\DISPLAY\0000..0002 in addition
    // to the managed 0003). Any of those matching made this report "the virtual
    // display is already up", so the host never started the one it actually
    // captures - a headless desktop was never brought up.
    //
    // Compare the full instance id instead, folding case and allowing a driver
    // that appends a further \... segment. Device instance ids are case
    // insensitive, hence the wide _wcsicmp-style comparison below.
    return any_display_device(
        [](const wchar_t* instance) {
            const std::size_t length = std::wcslen(kVirtualDisplayInstance);
            if (_wcsnicmp(instance, kVirtualDisplayInstance, length) != 0) return false;
            // Either the id ends right there, or the next character starts a
            // further segment (ROOT\DISPLAY\0003\...). Anything else - 00030 - is
            // a different device.
            const wchar_t next = instance[length];
            return next == L'\0' || next == L'\\';
        },
        /*require_started=*/true);
}

bool VirtualDisplayManager::can_manage() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

bool VirtualDisplayManager::enable(std::string& error) {
    if (virtual_display_present()) return true;
    if (!can_manage()) {
        error = "enabling the virtual display needs administrator rights "
                "(start the host with --admin)";
        return false;
    }
    if (!set_device_state(/*enable=*/true, error)) {
        return false;
    }
    // ★ No Sleep and no timeout here. This runs on the session loop, so a
    // settle delay is a frame freeze of exactly that length, and the previous
    // subprocess version's cap was a freeze too - just a shorter, unbounded-
    // outcome one. The class installer returns when the device is started; the
    // caller still waits kVirtualDisplaySettleAfter between device actions and
    // re-reads the state on its next poll, which is where "did it come up"
    // belongs.
    if (!virtual_display_present()) {
        error = "the virtual display did not come up after the device change";
        return false;
    }
    return true;
}

bool VirtualDisplayManager::disable(std::string& error) {
    if (!virtual_display_present()) return true;
    if (!can_manage()) {
        error = "disabling the virtual display needs administrator rights "
                "(start the host with --admin)";
        return false;
    }
    if (!set_device_state(/*enable=*/false, error)) {
        return false;
    }
    // No Sleep here either; see enable().
    return !virtual_display_present();
}

VirtualDisplayManager::DisplayAction VirtualDisplayManager::decide_action(
    std::uint32_t usable_displays, bool virtual_up, bool no_usable_display) {
    // ★★ While the virtual display is up, ONE OF THE ATTACHED OUTPUTS IS THE
    // VIRTUAL DISPLAY ITSELF. Every rule below that asks "is another display
    // serving the session?" has to subtract it first. Forgetting that is what
    // made this policy flap twice, the second time in 0.7.11 - and the log is
    // unambiguous (measured 2026-09-27, monitor switched off):
    //
    //   03:36:03 disable (frames are flowing, a physical monitor is serving)
    //   03:36:03 capture rebuild failed: display output index is out of range  <- 0 outputs
    //   03:36:12 enable (nothing is attached)                                 <- 0 attached
    //   03:36:16 capture rebuilt: output=0 size=1920x1080                     <- that is the VDD
    //   03:36:16 capture recovered after 10 failure(s)                        <- frames now flow
    //   03:36:25 disable (frames are flowing, a physical monitor is serving)  <- so it switches it off
    //   ... and round again, about every 30 seconds, for as long as the session lasts.
    //
    // Nothing physical was attached; the frames were coming OUT OF the virtual
    // display. Reading `usable_displays == 1` as "a physical monitor is
    // serving" switched off the only display the capture had, which starved the
    // capture again, which brought it straight back. To the operator that is
    // the picture coming and going.
    const std::uint32_t others =
        (virtual_up && usable_displays > 0) ? usable_displays - 1 : usable_displays;

    // ★★★ 0.7.21: THE FRAME-BASED TEST IS GONE FROM THIS POLICY, and that is the
    // point. The virtual display exists to give the session a screen to capture;
    // whether frames happen to be flowing is a different question, and one the
    // virtual display can itself change. While it was allowed to enable, bringing
    // it up or down invalidated the D3D duplication, the capture ran six seconds
    // without three frames in a row, the frame test called that "starved" and
    // brought it straight back - a loop the policy drove by itself. Measured
    // 2026-09-27 16:34-16:36 with every monitor switched ON:
    //
    //   16:34:58 enable (capture is starved with 2 usable display(s) still present)
    //   16:35:21 disable (the capture is healthy and a physical monitor is serving)
    //   16:35:55 enable (capture is starved with 2 usable display(s) still present)
    //   16:36:04 disable (the capture is healthy and a physical monitor is serving)
    //
    // The frame test was written when a switched-off panel could not be told from
    // an idle desktop. `has_monitor` answers that properly now - a panel that is
    // off loses its monitor device - so the test is redundant, and keeping it is
    // the "old workaround outliving its reason" that becomes the next bug
    // (see 0.7.20, where the neighbouring count test had done exactly that).
    // A capture that is broken while a display IS present is not something a
    // virtual display can fix; that needs the capture target to be re-selected.
    if (!no_usable_display) {
        if (virtual_up && others > 0) {
            return DisplayAction::Disable;
        }
        return DisplayAction::None;
    }
    // No usable display: this is exactly what the virtual display is for.
    return virtual_up ? DisplayAction::None : DisplayAction::Enable;
}

VirtualDisplayManager::DisplayAction VirtualDisplayManager::apply_client_request(
    DisplayAction policy_action, bool virtual_up, bool client_keeps_virtual_display) {
    // No request, no opinion: the policy's own answer stands unchanged.
    if (!client_keeps_virtual_display) return policy_action;

    // ★★ The request means one thing - "my state must be up" - and it is answered from the
    // CURRENT state rather than from the action, because the two directions are different
    // problems with different answers:
    //
    //   down -> **enable**. This is the half 0.8.9 was missing, and the reason a host with a
    //           physical monitor attached did nothing at all when asked: decide_action() only
    //           ever enables for `no_usable_display`, and that is false here by construction
    //           (the request exists precisely because a physical screen IS attached).
    //
    //   up   -> **suppress a disable**. The physical monitor coming back must not end the
    //           screen this session asked for. Anything else the policy wants (None) passes
    //           through untouched.
    //
    // Returning None rather than the original Disable is what lets the caller's log line say
    // "this was held back" instead of printing the action it did not take.
    //
    // ★ Up: the request can only ever HOLD it up, so nothing here may yield Enable - including an
    //   Enable the policy handed in. decide_action() never produces that combination (with the
    //   virtual display up its answers are Disable or None), but collapsing it to None keeps the
    //   contract readable: **virtual_up == true must never come out as Enable.** A state that
    //   already holds should not turn into a device transition.
    if (!virtual_up) return DisplayAction::Enable;
    if (policy_action == DisplayAction::Enable) return DisplayAction::None;
    if (policy_action == DisplayAction::Disable) return DisplayAction::None;
    return policy_action;
}

std::string describe_display_action(VirtualDisplayManager::DisplayAction action,
                                    std::uint32_t usable_displays, bool virtual_up,
                                    [[maybe_unused]] bool capture_starved) {
    switch (action) {
    case VirtualDisplayManager::DisplayAction::Disable:
        // The capture is healthy while the VDD is up and something other than
        // the VDD has turned up, so the VDD is redundant.
        //
        // ★ "Healthy", not "frames are flowing": since 0.7.13 the decision is
        // driven by whether the capture is alive, and an untouched desktop is
        // alive without producing frames (see DesktopCapture::acquire's
        // no_frame). Calling that "frames are flowing" was literally untrue and
        // is exactly the kind of wording that misleads whoever reads the log
        // next - this file has already been misread that way once.
        return "disable (the capture is healthy and a physical monitor is serving)";
    case VirtualDisplayManager::DisplayAction::Enable:
        // No usable display is conclusive on its own and is reported as such
        // even if the capture also happens to be starved; naming the count is
        // only interesting when Windows still claims to have a usable screen.
        if (usable_displays == 0) return "enable (no usable display)";
        return "enable (capture is starved with " + std::to_string(usable_displays) +
               " usable display(s) still present)";
    case VirtualDisplayManager::DisplayAction::None:
        break;
    }
    // Nothing to do. Name which no-op this is: "keep enabled" and "keep
    // disabled" mean very different things to whoever reads the log.
    if (virtual_up) {
        // While the virtual display is up it is always one of the attached
        // outputs, so "usable_displays == 0" cannot happen here - ask about
        // the OTHER displays instead, or the wording calls a virtual display a
        // physical one and hides exactly the state the operator needs to see.
        const std::uint32_t others = usable_displays > 0 ? usable_displays - 1 : 0;
        if (others == 0) return "keep enabled (it is the only display left)";
        return "keep enabled (no new display has appeared since it came up)";
    }
    if (usable_displays == 0) {
        return "keep disabled (no usable display yet, waiting for the starvation timer)";
    }
    // ★ "the capture is healthy", not "frames are flowing": an untouched desktop
    // produces no frames and is still perfectly healthy (0.7.13).
    return "keep disabled (a physical monitor is attached and the capture is healthy)";
}

} // namespace remoe
