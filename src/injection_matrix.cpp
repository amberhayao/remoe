// Isolated answer to ONE question, with no host, no WebRTC and no client:
//
//   On the Winlogon desktop, as SYSTEM, with the calling thread demonstrably
//   attached to it, which of the documented injection forms does Windows accept?
//
// The host's log currently says every form is refused with ERROR_ACCESS_DENIED:
//
//     [input] type=9 ... injected=REJECTED desktop=Winlogon input_desktop=Winlogon err=5
//
// That is measured, but it is only ONE data point: the host sends scan codes with
// KEYEVENTF_SCANCODE and a dwExtraInfo marker. Parsec, which demonstrably works on
// this same machine, sends SendInput too - so the difference has to be in HOW the
// call is formed, not in whether the desktop accepts synthetic input at all.
//
// This program tries each form separately, each preceded by SetLastError(0), on
// the same attached thread, with a settle delay after the attach:
//
//   vk only            wVk, no flags
//   vk + KEYUP
//   scan code only     KEYEVENTF_SCANCODE
//   scan + KEYUP
//   vk + dwExtraInfo marker        (what the host does today)
//   scan + dwExtraInfo marker
//   keybd_event vk
//   keybd_event scan code
//   unicode            KEYEVENTF_UNICODE (the text-input path)
//   mouse relative move
//
// Build as part of remoe_host; run it through the service so it is SYSTEM+session 1:
//   remoe_host.exe --install-service --injection-matrix --injection-output <path>
//   <lock the PC, wait for the round to run, unlock>
//   remoe_host.exe --uninstall-service

#include <Windows.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <fstream>
#include <string>

namespace remoe {
namespace {

void log_line(std::ofstream& log, const std::string& text) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char stamp[40]{};
    std::snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u.%03u ", now.wHour, now.wMinute,
                  now.wSecond, now.wMilliseconds);
    log << stamp << text << '\n';
    log.flush();
}

std::string name_of(HDESK desktop) {
    if (!desktop) return "<null>";
    DWORD needed = 0;
    GetUserObjectInformationW(desktop, UOI_NAME, nullptr, 0, &needed);
    if (needed == 0) return "<no name>";
    std::wstring wide(needed / sizeof(wchar_t) + 1, L'\0');
    if (!GetUserObjectInformationW(desktop, UOI_NAME, wide.data(),
                                   static_cast<DWORD>(wide.size() * sizeof(wchar_t)),
                                   &needed)) {
        return "<name failed>";
    }
    // `needed` is BYTES and includes the NUL; keeping it made every name compare
    // unequal to "Winlogon" (see secure_desktop.cpp).
    wide.resize(needed / sizeof(wchar_t));
    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    std::string out;
    for (wchar_t c : wide) out.push_back(c < 128 ? static_cast<char>(c) : '?');
    return out;
}

// Run one attempt: clear the error, call, report the CALL's own result.
void attempt(std::ofstream& log, const char* label, const std::function<void()>& call) {
    SetLastError(ERROR_SUCCESS);
    call();
    const DWORD error = GetLastError();
    log_line(log, std::string("  ") + label + "  ->  " +
                      (error == ERROR_SUCCESS ? "ACCEPTED" : "refused") + "  (Win32 " +
                      std::to_string(error) + ")");
}

void run_matrix(std::ofstream& log, int round) {
    log_line(log, "===== round " + std::to_string(round) + " =====");
    log_line(log, "  thread desktop : " + name_of(GetThreadDesktop(GetCurrentThreadId())));

    HDESK input = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!input) {
        input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS |
                                                 DESKTOP_SWITCHDESKTOP |
                                                 DESKTOP_CREATEWINDOW | DESKTOP_ENUMERATE |
                                                 DESKTOP_HOOKCONTROL | DESKTOP_JOURNALPLAYBACK |
                                                 DESKTOP_JOURNALRECORD | DESKTOP_SWITCHDESKTOP);
    }
    if (!input) {
        log_line(log, "  OpenInputDesktop FAILED, Win32 " + std::to_string(GetLastError()));
        return;
    }
    log_line(log, "  input desktop  : " + name_of(input));
    if (!SetThreadDesktop(input)) {
        log_line(log, "  SetThreadDesktop FAILED, Win32 " + std::to_string(GetLastError()));
        CloseDesktop(input);
        return;
    }
    // The attach is what makes this thread able to inject at all; settle so the
    // measurement is of the steady state, not of a transition.
    Sleep(1500);
    log_line(log, "  attached to    : " + name_of(GetThreadDesktop(GetCurrentThreadId())));
    log_line(log, "");

    const ULONG_PTR marker = static_cast<ULONG_PTR>(UINT64_C(0x524D4F45494E5054)); // "RMOEINPT"

    attempt(log, "vk F24, no flags        ", [] {
        INPUT in[2]{};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wVk = VK_F24;
        in[1] = in[0];
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    });

    attempt(log, "scan F24, no flags      ", [] {
        INPUT in[2]{};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wScan = 0x88;
        in[0].ki.dwFlags = KEYEVENTF_SCANCODE;
        in[1] = in[0];
        in[1].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    });

    attempt(log, "vk F24 + marker         ", [marker] {
        INPUT in[2]{};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wVk = VK_F24;
        in[0].ki.dwExtraInfo = marker;
        in[1] = in[0];
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    });

    attempt(log, "scan F24 + marker       ", [marker] {
        INPUT in[2]{};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wScan = 0x88;
        in[0].ki.dwFlags = KEYEVENTF_SCANCODE;
        in[0].ki.dwExtraInfo = marker;
        in[1] = in[0];
        in[1].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    });

    attempt(log, "unicode char            ", [] {
        INPUT in[2]{};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wScan = L'a';
        in[0].ki.dwFlags = KEYEVENTF_UNICODE;
        in[1] = in[0];
        in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    });

    attempt(log, "keybd_event vk          ", [] {
        keybd_event(VK_F24, 0, 0, 0);
        keybd_event(VK_F24, 0, KEYEVENTF_KEYUP, 0);
    });

    attempt(log, "keybd_event scan        ", [] {
        keybd_event(0, 0x88, KEYEVENTF_SCANCODE, 0);
        keybd_event(0, 0x88, KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP, 0);
    });

    attempt(log, "mouse relative move     ", [] {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = 1;
        in.mi.dy = 0;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &in, sizeof(INPUT));
    });

    attempt(log, "mouse_event move        ", [] { mouse_event(MOUSEEVENTF_MOVE, 1, 0, 0, 0); });

    attempt(log, "PostMessage WM_KEYDOWN  ", [] {
        HWND foreground = GetForegroundWindow();
        if (foreground) {
            PostMessageW(foreground, WM_KEYDOWN, 'A', 0);
            PostMessageW(foreground, WM_KEYUP, 'A', 0);
        }
    });

    log_line(log, "");
    CloseDesktop(input);
}

}  // namespace

// Called from main.cpp for --injection-matrix. Watches for the lock screen and runs
// the matrix twice per lock (immediately and after the screen settles).
int run_injection_matrix(const std::string& output_path) {
    std::ofstream log(output_path, std::ios::app);
    if (!log) return 1;

    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    log_line(log, "########## injection matrix ##########");
    log_line(log, "  process is LocalSystem : " +
                      std::string([] {
                          BYTE sid[SECURITY_MAX_SID_SIZE]{};
                          DWORD size = sizeof(sid);
                          if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &size)) return false;
                          BOOL member = FALSE;
                          return CheckTokenMembership(nullptr, sid, &member) && member;
                      }()
                                      ? "yes"
                                      : "no"));
    log_line(log, "  session                : " + std::to_string(session));
    log_line(log, "  thread desktop         : " + name_of(GetThreadDesktop(GetCurrentThreadId())));
    log_line(log, "  waiting for the lock screen (180 s)");

    int rounds = 0;
    std::string previous;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
    while (std::chrono::steady_clock::now() < deadline) {
        HDESK current = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        std::string name = "<none>";
        if (current) {
            name = name_of(current);
            CloseDesktop(current);
        }
        if (name != previous) {
            log_line(log, "  input desktop: " + previous + " -> " + name);
            previous = name;
            if (name == "Winlogon") {
                run_matrix(log, ++rounds);
                Sleep(4000);
                log_line(log, "  (re-running on the settled lock screen)");
                run_matrix(log, ++rounds);
            }
        }
        Sleep(250);
    }
    log_line(log, "########## matrix finished, " + std::to_string(rounds) +
                      " round(s) ##########");
    return 0;
}

}  // namespace remoe
