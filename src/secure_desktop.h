#pragma once

#include <Windows.h>

#include <chrono>
#include <cstdint>
#include <string>

namespace remoe {

// ============================================================================
// Secure-desktop attachment - the same method Parsec uses, in user mode only.
// ============================================================================
//
// Windows keeps three desktops on the interactive window station Winsta0:
// Default, ScreenSaver and Winlogon (learn.microsoft.com/windows/win32/winstation/
// desktops). While the PC is locked, or a UAC prompt is up, the *input desktop* is
// Winlogon and not Default. A host that just runs on Default then hits two walls:
//
//   1. IDXGIOutput1::DuplicateOutput fails with E_ACCESSDENIED (0x80070005).
//      Captured on this machine: remoe_host_capture.log 2026-10-23 11:20:00 /
//      11:21:16. The capture loop files that under "transient", keeps the last good
//      frame and retries forever - which is exactly the frozen picture the phone
//      shows.
//   2. SendInput inserts at the desktop the calling THREAD is attached to, so keys
//      go to Default while the PIN field lives on Winlogon.
//
// The remedy is the one Parsec documents and implements: its docs say the service
// exists "in order to pass inputs and capture anything with elevated permissions,
// such as ... Windows' lock screen, UAC", and parsecd.dll literally imports
// OpenInputDesktop and SetThreadDesktop next to SendInput. pservice.exe imports
// sas.dll!SendSAS and reads SoftwareSASGeneration for Ctrl+Alt+Del.
//
//     OpenInputDesktop -> SetThreadDesktop(that desktop) -> SendInput / Duplicate
//
// Attaching is a per-THREAD property, so this must be driven from the one thread
// that does both capture and injection. SetThreadDesktop fails with
// ERROR_INVALID_PARAMETER (87) on a thread that owns windows or hooks, and with
// ERROR_BUSY (170) when another thread shares the desktop - the host's main loop
// has neither, which is what makes this work here at all.
//
// It needs LocalSystem inside the interactive session: the Winlogon desktop's
// security descriptor admits a very restricted set of SIDs, LocalSystem among them,
// while an ordinary administrator gets ERROR_ACCESS_DENIED. That is the worker the
// service already launches with CreateProcessAsUserW(session_id).
//
// ★ This does not pretend to defeat anything. SendInput is subject to UIPI and the
// secure desktop may reject synthetic input; what this module guarantees is that
// the real lock screen is CAPTURED (no more frozen frame) and that injection lands
// on the desktop that owns the input queue. Whether the lock screen accepts it is
// measured and logged, never assumed.

class SecureDesktop {
public:
    SecureDesktop() = default;
    SecureDesktop(const SecureDesktop&) = delete;
    SecureDesktop& operator=(const SecureDesktop&) = delete;
    ~SecureDesktop();

    // What this thread is attached to ("Default", "Winlogon", ...) or a diagnostic.
    [[nodiscard]] static std::string current_desktop_name();

    // What currently receives input, or "<open failed N>". Opening Winlogon needs
    // LocalSystem; an ordinary process gets 5, a session-0 process gets 1.
    [[nodiscard]] static std::string input_desktop_name();

    // True when the desktop that receives input right now is a secure one. Used by
    // the capture path to say WHY a duplication failed instead of guessing.
    [[nodiscard]] static bool input_desktop_is_secure();

    // Put this thread on the desktop that currently receives input. Returns true
    // when something happened worth a log line (a switch, a new failure reason);
    // take_note() then holds the text.
    //
    // `min_interval` throttles the OpenInputDesktop probe: input events arrive at
    // mouse-move rates, and one desktop query per event would be pure overhead. The
    // capture loop passes zero (it wants every frame to be honest about the desktop)
    // and the injection path passes a few hundred milliseconds; a SendInput that
    // FAILS should pass zero to force a re-check right away.
    bool follow_input_desktop(std::chrono::milliseconds min_interval = std::chrono::milliseconds(0));

    // Consume the text describing the last follow_input_desktop() event. Passing
    // nothing is not "not logging" - the note is cleared so the same condition is
    // never reported twice.
    [[nodiscard]] const std::string& take_note();

    [[nodiscard]] bool on_secure_desktop() const { return on_secure_desktop_; }
    [[nodiscard]] const std::string& desktop_name() const { return current_name_; }

    // Ctrl+Alt+Del. Requires this process to be a service (or uiAccess) and the
    // policy HKLM\...\Policies\System\SoftwareSASGeneration to allow it - the same
    // condition Parsec has. Returns false with a reason; never throws.
    static bool send_sas(std::string& reason);

private:
    bool attach(HDESK desktop, const std::string& name);
    void detach();

    HDESK original_{nullptr};  // the thread's original desktop; never closed by us
    HDESK attached_{nullptr};  // opened by us; closed when leaving
    std::string current_name_;
    std::string note_;
    std::string cached_;
    // Last rejection reason, kept across take_note() so the SAME refusal is not
    // reported every frame. (The first build compared against note_, which the
    // caller had already consumed - so the line repeated ~3x/second on a locked
    // machine.) Cleared as soon as an open succeeds.
    std::string last_reason_;
    bool failed_probe_{false};
    bool on_secure_desktop_{false};
    std::chrono::steady_clock::time_point last_probe_{};
    bool probed_once_{false};
};

[[nodiscard]] std::string win32_error_text(unsigned long error);

// ─────────────────────────────────────────────────────────────────────────────
// Diagnostic: what a SYSTEM process in the INTERACTIVE SESSION can actually do
// while the PC is locked. Writes findings to `path`, never throws.
//
// Why this exists instead of trusting the note in 技术实现 §24.2: that measurement
// was taken during the desktop transition and did not clear GetLastError before
// SendInput, so "accepted 0/2, GetLastError=5" cannot be attributed to the secure
// desktop - GetLastError is only meaningful when SendInput itself returned 0 on
// this call. Parsec claims to pass input on the lock screen, so the honest
// question is "does a properly sequenced attempt work here", not "does one
// sample from a transition fail".
// ★ Removed 2026-10-24: run_secure_desktop_probe and run_thread_arrangement_probe lived
//   here. Their implementation files (secure_desktop_probe.cpp, thread_arrangement_probe.cpp)
//   were deleted during the probe cleanup, but the declarations stayed - a trap for the next
//   caller. Both questions they answered are settled and recorded:
//     * SendInput is refused on Winlogon in every form measured -> the reproducible proof
//       survives in src/injection_matrix.cpp (run_injection_matrix, declared below).
//     * Thread arrangement made no difference.
// Diagnostic, and the one that decides whether a driver is really needed.
//
// The host log says SendInput on the lock screen returns ERROR_ACCESS_DENIED. But
// the host sends ONE form of the call: scan codes with KEYEVENTF_SCANCODE and a
// dwExtraInfo marker. "That form is refused" and "synthetic input cannot reach the
// lock screen" are different claims, and only the second one justifies a kernel
// driver. Parsec demonstrably types on this machine's lock screen while shipping no
// keyboard HID device at all (parsecvusba.sys runs but enumerates nothing), so the
// difference has to be in HOW the call is formed.
//
// This runs the lock-screen matrix: vk, scan code, each with and without the
// marker, with and without KEYEVENTF_EXTENDEDKEY, plus keybd_event and a mouse
// move - each with GetLastError cleared first, on a thread already attached to
// Winlogon. Whatever comes back ACCEPTED is a usable path without a driver.
int run_injection_matrix(const std::string& output_path);


}  // namespace remoe
