#include "secure_desktop.h"

#include <Windows.h>

#include <chrono>
#include <string>

namespace remoe {
namespace {

// Desktop names are ASCII in practice; a narrow copy avoids a code-page decision
// in the log without losing anything that matters.
std::string to_narrow(const std::wstring& wide) {
    std::string narrow;
    narrow.reserve(wide.size());
    for (wchar_t character : wide) {
        narrow.push_back(character < 128 ? static_cast<char>(character) : '?');
    }
    return narrow;
}

std::string name_of_desktop(HDESK desktop) {
    if (!desktop) return "<null>";
    // ★ The size query is EXPECTED to fail: GetUserObjectInformationW returns FALSE
    //   with ERROR_INSUFFICIENT_BUFFER (122) and fills `needed` - that is how this
    //   API reports the required size. Treating that as an error made every call
    //   report "<name failed 122>"; the unit test caught it before a lock screen did,
    //   and with it the module could never have compared desktop names at all.
    DWORD needed = 0;
    SetLastError(ERROR_SUCCESS);
    GetUserObjectInformationW(desktop, UOI_NAME, nullptr, 0, &needed);
    if (needed == 0) {
        return "<name failed " + std::to_string(GetLastError()) + ">";
    }
    std::wstring wide(needed / sizeof(wchar_t) + 1, L'\0');
    if (!GetUserObjectInformationW(desktop, UOI_NAME, wide.data(),
                                   static_cast<DWORD>(wide.size() * sizeof(wchar_t)),
                                   &needed)) {
        return "<name failed " + std::to_string(GetLastError()) + ">";
    }
    // ★ `needed` counts BYTES and includes the terminating NUL. Resizing to
    //   needed/sizeof(wchar_t) therefore kept that NUL inside the string, so every
    //   name came back as "Winlogon\0" - which printed as "Winlogon " (invisible
    //   trailing character) and, more importantly, compared UNEQUAL to "Winlogon".
    //
    //   Consequence: is_secure_name() never matched, on_secure_desktop() stayed
    //   false forever, and the "is this the lock screen" branch was dead code even
    //   though the desktop had been switched correctly. It also made every note say
    //   "(back to the user desktop)" - the label bug I "fixed" earlier by looking at
    //   the destination name, which could not have worked either.
    //
    //   Trim both the NUL and anything after it.
    wide.resize(needed / sizeof(wchar_t));
    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    return to_narrow(wide);
}

// The rights a host actually needs: the input calls plus the right to switch to
// the desktop. MAXIMUM_ALLOWED would also open it, but it hides WHICH right was
// missing - and "a right was missing" is the answer this module exists to log.
constexpr DWORD kInputDesktopAccess =
    DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP;

bool is_secure_name(const std::string& name) { return name == "Winlogon" || name == "ScreenSaver"; }

// After OpenInputDesktop is refused, ask again no faster than this. A denial is a
// property of the process's token, not a transient event, so retrying per frame only
// burns CPU and buries the log.
constexpr std::chrono::milliseconds kDeniedRetryInterval{2000};

}  // namespace

std::string win32_error_text(unsigned long error) {
    char* buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&buffer), 0, nullptr);
    std::string text;
    if (length && buffer) {
        text.assign(buffer, length);
        while (!text.empty() &&
               (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
            text.pop_back();
        }
    }
    if (buffer) LocalFree(buffer);
    if (text.empty()) text = "unknown error";
    return text + " (Win32 " + std::to_string(error) + ")";
}

std::string SecureDesktop::current_desktop_name() {
    HDESK desktop = GetThreadDesktop(GetCurrentThreadId());
    if (!desktop) return "<thread desktop failed " + std::to_string(GetLastError()) + ">";
    return name_of_desktop(desktop);
}

std::string SecureDesktop::input_desktop_name() {
    SetLastError(ERROR_SUCCESS);
    HDESK desktop = OpenInputDesktop(0, FALSE, kInputDesktopAccess);
    if (!desktop) return "<open failed " + std::to_string(GetLastError()) + ">";
    const std::string name = name_of_desktop(desktop);
    CloseDesktop(desktop);
    return name;
}

bool SecureDesktop::input_desktop_is_secure() { return is_secure_name(input_desktop_name()); }

SecureDesktop::~SecureDesktop() { detach(); }

bool SecureDesktop::attach(HDESK desktop, const std::string& name) {
    // The thread's own desktop handle belongs to the system and must never be
    // closed, which is why it is kept apart from the handles this object opens.
    if (!original_) original_ = GetThreadDesktop(GetCurrentThreadId());
    if (!SetThreadDesktop(desktop)) {
        const DWORD error = GetLastError();
        note_ = "secure desktop: SetThreadDesktop(" + name + ") failed - " +
                win32_error_text(error);
        // 170 ERROR_BUSY / 87 ERROR_INVALID_PARAMETER: the thread owns a window or
        // a hook, or another thread shares its desktop. Nothing to undo.
        CloseDesktop(desktop);
        return false;
    }
    // Close the previous desktop only AFTER the switch: Windows keeps the thread's
    // own reference alive, so closing afterwards is the safe order.
    if (attached_ && attached_ != desktop) CloseDesktop(attached_);
    attached_ = desktop;
    current_name_ = name;
    on_secure_desktop_ = is_secure_name(name);
    return true;
}

void SecureDesktop::detach() {
    if (!attached_) return;
    if (original_) {
        SetThreadDesktop(original_);
        original_ = nullptr;
    }
    CloseDesktop(attached_);
    attached_ = nullptr;
    current_name_.clear();
    on_secure_desktop_ = false;
}

bool SecureDesktop::follow_input_desktop(std::chrono::milliseconds min_interval) {
    // Throttle: the injection path calls this per input event, and those arrive at
    // mouse-move rates. The capture loop passes 0 and stays exact.
    //
    // ★ After a denial the effective interval is raised to kDeniedRetryInterval: a
    //   host that is not LocalSystem can NEVER open the Winlogon desktop, so asking
    //   every frame is pure waste (measured 2026-10-23: ~3 log lines/second for the
    //   whole lock, on a machine where the answer cannot change).
    const auto now = std::chrono::steady_clock::now();
    // ★ (std::max) with parentheses: <Windows.h> defines max/min as macros, so the
    //   plain call expands to nonsense. -DNOMINMAX is not set for every target here.
    const auto effective_interval =
        failed_probe_ ? (std::max)(min_interval, kDeniedRetryInterval) : min_interval;
    if (probed_once_ && now - last_probe_ < effective_interval) return false;
    probed_once_ = true;
    last_probe_ = now;

    SetLastError(ERROR_SUCCESS);
    HDESK input = OpenInputDesktop(0, FALSE, kInputDesktopAccess);
    if (!input) {
        const DWORD error = GetLastError();
        // ★ Report each DISTINCT reason ONCE.
        //
        // Measured 2026-10-23 17:10 on this machine: a host started with --admin as
        // DESKTOP-CT9J3NG\amber gets ERROR_ACCESS_DENIED here for the whole lock. It
        // is not a transient: the Winlogon desktop's DACL admits a very restricted
        // set of SIDs (LocalSystem among them) and an ordinary administrator is
        // simply not on it.
        //
        // `last_reason_` is NOT cleared by take_note(), which is the bug the first
        // build had: the note was consumed by the caller, and the comparison against
        // the now-empty note_ never matched again, so the line repeated every frame.
        const std::string reason =
            "secure desktop: OpenInputDesktop failed - " + win32_error_text(error);
        bool fresh = false;
        if (reason != last_reason_) {
            last_reason_ = reason;
            note_ = reason +
                    (error == ERROR_ACCESS_DENIED
                         ? " - this process is not LocalSystem, so the Winlogon desktop is "
                           "closed to it; run the host through its service to capture the "
                           "lock screen"
                         : "");
            fresh = true;
        }
        failed_probe_ = true;
        return fresh;
    }
    if (failed_probe_) {
        failed_probe_ = false;
        last_reason_.clear();
    }

    const std::string name = name_of_desktop(input);
    // Compare by NAME, not by handle: two opens of the same desktop return
    // different handle values, so comparing handles would re-attach every frame.
    const std::string here = current_name_.empty() ? current_desktop_name() : current_name_;
    if (name == here) {
        CloseDesktop(input);
        const bool secure = is_secure_name(name);
        if (secure != on_secure_desktop_) {
            on_secure_desktop_ = secure;
            note_ = "secure desktop: input desktop is " + name;
            return true;
        }
        return false;
    }

    // attach() takes ownership of `input` either way: on success it becomes
    // attached_, on failure it has already been closed. So it must never be closed
    // again here.
    if (!attach(input, name)) return true;  // note_ explains why

    // ★ The label is decided by the DESTINATION name, not by on_secure_desktop_.
    //   attach() has already updated that flag by now, so using it here printed
    //   "Default -> Winlogon (back to the user desktop)" on every lock - a label
    //   that points the reader at the wrong direction at exactly the moment they
    //   are trying to work out what happened.
    note_ = "secure desktop: " + here + " -> " + name +
            (is_secure_name(name) ? " (lock screen / UAC: capturing and injecting here)"
                                  : " (back to the user desktop)");
    return true;
}

const std::string& SecureDesktop::take_note() {
    static const std::string empty;
    if (note_.empty()) return empty;
    cached_ = note_;
    note_.clear();
    return cached_;
}

bool SecureDesktop::send_sas(std::string& reason) {
    // sas.dll exists from Windows 7 on. Loaded dynamically so a stripped-down
    // install degrades to a clear message instead of failing to start the host.
    using SendSasFn = VOID(WINAPI*)(BOOL);
    HMODULE module = LoadLibraryW(L"sas.dll");
    if (!module) {
        reason = "sas.dll not available - " + win32_error_text(GetLastError());
        return false;
    }
    const auto send_sas = reinterpret_cast<SendSasFn>(
        reinterpret_cast<void*>(GetProcAddress(module, "SendSAS")));
    if (!send_sas) {
        reason = "sas.dll has no SendSAS export";
        FreeLibrary(module);
        return false;
    }
    // AsUser = FALSE: this is the LocalSystem service, not the interactive user.
    // SendSAS returns void; the real gate is the policy check inside Winlogon, so
    // the policy is read back and reported - otherwise "Ctrl+Alt+Del did nothing"
    // has no explanation anywhere.
    send_sas(FALSE);
    FreeLibrary(module);

    DWORD value = 0;
    DWORD size = sizeof(value);
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", 0,
                      KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        RegQueryValueExW(key, L"SoftwareSASGeneration", nullptr, nullptr,
                         reinterpret_cast<BYTE*>(&value), &size);
        RegCloseKey(key);
    }
    reason = value == 0
                 ? "SendSAS called, but SoftwareSASGeneration=0 so services may not simulate SAS"
                 : "SendSAS called (SoftwareSASGeneration=" + std::to_string(value) + ")";
    return true;
}

}  // namespace remoe
