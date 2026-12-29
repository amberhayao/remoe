/*
 * Automatic tscon - see auto_tscon.h for what this is for and what it deliberately does NOT do.
 *
 * The loop is intentionally simple and polling-based: WTS session notifications require a hidden
 * window and a message pump, and the decision here is cheap (one WTSEnumerateSessionsW plus one
 * OpenInputDesktop every two seconds). The project already prefers the boring option for things that
 * run for weeks.
 */

#include "auto_tscon.h"

// ★ The desktop-environment snapshot/restore (display modes + default audio endpoint). It was
//   written for the host-driven RDP attempt and then left uncalled when that attempt was deleted;
//   the user noticed ("为什么你没做自动恢复声音输出设备这个"). Wired in here because this is the only
//   place that performs the tscon hand-back.
#include "desktop_environment.h"

#include <Windows.h>
#include <wtsapi32.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace remoe {
namespace {

constexpr auto kPollInterval = std::chrono::seconds(2);

// How long an RDP session must exist before it is handed back. This is NOT a guess about
// authentication speed: it stops a session that is still being created from being moved mid-setup.
// Measured on this machine: an RDP logon to a local address settles in well under a second.
constexpr auto kSettleTime = std::chrono::seconds(2);

// Writes one line into the host's capture log.
//
// ★ Appends directly instead of calling main.cpp's append_capture_log(): that function lives in
//   main.cpp's anonymous namespace and is not reachable from here, and the log format is a single
//   "HH:MM:SS.mmm text" line that is trivial to reproduce. Using the same file matters more than
//   sharing the function - a diagnostic nobody can find is not a diagnostic.
void log_line(const std::string& text) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char stamp[32]{};
    std::snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u.%03u ", now.wHour, now.wMinute,
                  now.wSecond, now.wMilliseconds);

    constexpr const wchar_t* kLogPath = L"C:\\Program Files\\remoe\\remoe_host_capture.log";
    HANDLE file = CreateFileW(kLogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const std::string line = std::string(stamp) + "[tscon] " + text + "\r\n";
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}

// Is the PC locked right now? Same test the rest of the host uses: the input desktop is Winlogon.
// Is a session currently ATTACHED AND ACTIVE on the physical console?
//
// ★ Measured on this machine 2026-10-25 23:41, RDP disconnected and the monitor showing a lock
//   screen:
//
//        SESSIONNAME   USERNAME   ID   STATE
//        services                 0    Disc
//        (RDP session)  amber     1    Disc
//        console                 14    Conn      <- WTSConnected, NOT WTSActive
//        rdp-tcp              65536    Listen
//
//   `WTSGetActiveConsoleSessionId()` answers 14, and 14 is WTSConnected. Treating "connected" as
//   "somebody can see a desktop" was wrong: a session that is only connected is attached to the
//   console but is NOT showing its desktop - that is precisely what a lock screen looks like.
//
//   So the test is WTSActive, and only WTSActive. On a genuinely unlocked desktop the console session
//   is Active; at a lock screen it is Connected.
bool console_session_is_attached() {
    const DWORD console_id = WTSGetActiveConsoleSessionId();
    if (console_id == 0xFFFFFFFFu) return false;

    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) {
        // Cannot enumerate: assume attached, i.e. do NOT unlock. Firing the hand-back on an
        // unlocked desktop would yank the picture away from the person in front of it.
        return true;
    }
    bool attached = false;
    for (DWORD index = 0; index < count; ++index) {
        const auto& session = sessions[index];
        if (session.SessionId != console_id) continue;
        attached = session.State == WTSActive;
        break;
    }
    WTSFreeMemory(sessions);
    return attached;
}

// Is the PHYSICAL machine sitting at a lock screen right now?
//
// ★★★ `OpenInputDesktop` ALONE IS NOT ENOUGH. It reports the desktop of the session that currently
//     owns the input queue - so once an RDP client has authenticated, that is Default (the RDP
//     desktop), and this function used to answer "not locked" while the physical monitor was still
//     showing the lock screen. Measured 2026-10-25 23:40:49:
//
//         23:40:49  state:unlocked [id=1 state=0 proto=2]   <- RDP had taken over, still "unlocked"
//
//     and nothing happened, exactly the "怎么现在又没有解锁了" report.
//
// So the answer is the OR of two independent facts:
//
//   (a) the input desktop is Winlogon  - the classic locked-at-the-console case, and
//   (b) the console session is NOT attached/active - which is what a lock screen looks like once
//       RDP has taken the session over (`query session` showed `console 14 Conn` + `rdp-tcp#0 1
//       Active`). This is the case that matters here, and (a) cannot see it.
//
// (b) is deliberately narrow: "console session is not the active console session" is true only
// while something else owns the machine's display - a lock screen or a remote session. On an
// ordinary unlocked desktop the console session IS the active console session.
bool desktop_is_locked() {
    // (a) the secure desktop owns input
    bool winlogon = false;
    HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) {
        winlogon = true;   // cannot ask -> treat as locked
    } else {
        wchar_t name[256]{};
        DWORD needed = 0;
        const BOOL ok = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed);
        CloseDesktop(desktop);
        if (!ok) {
            winlogon = true;
        } else {
            const std::wstring current = name;
            const std::wstring locked = L"winlogon";
            if (current.size() == locked.size()) {
                winlogon = true;
                for (std::size_t index = 0; index < current.size(); ++index) {
                    if (towlower(current[index]) != locked[index]) {
                        winlogon = false;
                        break;
                    }
                }
            }
        }
    }
    if (winlogon) return true;

    // (b) the console is not attached - RDP (or another session) owns the display
    return !console_session_is_attached();
}

// Every session that really is a REMOTE (RDP) logon and is currently active.
//
// ★★★ Do NOT identify RDP sessions by "session id != console session".
//     The first version did exactly that and broke on the first real test (2026-10-25 22:54:03):
//     while an RDP client takes over the machine, `WTSGetActiveConsoleSessionId()` returns
//     0xFFFFFFFF ("no session is attached to the console") - so the console session itself no longer
//     compared equal to that value, was treated as an RDP session, and the code tried to tscon the
//     very session the user was sitting in. The log showed "RDP session 1 appeared while locked",
//     which is the console session.
//
//     `WTSClientProtocolType` answers the actual question: 0 = console, 2 = RDP. That is a property
//     of how the session was created, not of which id Windows currently hands out as the console.
std::vector<DWORD> remote_sessions() {
    std::vector<DWORD> result;
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) return result;

    for (DWORD index = 0; index < count; ++index) {
        const auto& session = sessions[index];
        if (session.SessionId == 0) continue;
        if (session.State != WTSActive) continue;

        // Ask this session how it was connected.
        LPWSTR raw = nullptr;
        DWORD raw_size = 0;
        if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session.SessionId,
                                         WTSClientProtocolType, &raw, &raw_size)) {
            continue;
        }
        if (!raw) continue;
        const auto protocol = *reinterpret_cast<const USHORT*>(raw);
        WTSFreeMemory(raw);

        if (protocol != WTS_PROTOCOL_TYPE_RDP) continue;
        result.push_back(session.SessionId);
    }
    WTSFreeMemory(sessions);
    return result;
}

// The session id of an ACTIVE RDP session that has taken over the console, or 0.
//
// ★ This is the shape that actually happens on this machine: one session (id 1), and once an RDP
//   client connects, `WTSGetActiveConsoleSessionId()` answers 0xFFFFFFFF because nothing is attached
//   to the physical console any more, while session 1 reports protocol type RDP. The first version of
//   this module only looked for a SECOND session and therefore never fired.
DWORD active_rdp_over_console() {
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) return 0;

    DWORD found = 0;
    for (DWORD index = 0; index < count; ++index) {
        const auto& session = sessions[index];
        if (session.SessionId == 0) continue;
        if (session.State != WTSActive) continue;
        LPWSTR raw = nullptr;
        DWORD raw_size = 0;
        if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session.SessionId,
                                         WTSClientProtocolType, &raw, &raw_size) ||
            !raw) {
            continue;
        }
        const auto protocol = *reinterpret_cast<const USHORT*>(raw);
        WTSFreeMemory(raw);
        if (protocol == WTS_PROTOCOL_TYPE_RDP) {
            found = session.SessionId;
            break;
        }
    }
    WTSFreeMemory(sessions);
    return found;
}

bool hand_back_to_console(DWORD rdp_session) {    wchar_t command[256];
    std::swprintf(command, sizeof(command) / sizeof(command[0]),
                  L"tscon.exe %lu /dest:console", static_cast<unsigned long>(rdp_session));

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION info{};
    // ★ CREATE_NO_WINDOW: this service has no console; without it every tscon would flash one.
    if (!CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &startup, &info)) {
        log_line("tscon could not be started for session " + std::to_string(rdp_session));
        return false;
    }
    // tscon finishes as soon as it has moved the session; a long wait only delays the next poll.
    const DWORD wait = WaitForSingleObject(info.hProcess, 15000);
    DWORD code = 0xFFFFFFFFu;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(info.hProcess, &code);
    else TerminateProcess(info.hProcess, 1);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);

    if (wait != WAIT_OBJECT_0) {
        log_line("tscon timed out for session " + std::to_string(rdp_session));
        return false;
    }
    if (code != 0) {
        log_line("tscon failed for session " + std::to_string(rdp_session) + " (exit " +
                 std::to_string(code) + ")");
        return false;
    }
    return true;
}

}  // namespace

void run_auto_tscon_loop(void* stop_event) {
    const HANDLE stop = static_cast<HANDLE>(stop_event);

    // Session ids already handed back, so a session cannot be moved twice. Bounded in practice by
    // how many RDP logons happen in one service lifetime.
    std::unordered_set<DWORD> handled;

    // When each candidate session was first seen, for the settle check.
    std::unordered_map<DWORD, std::chrono::steady_clock::time_point> first_seen;

    // Debounced lock state, recomputed once per poll above. Declared here so both the diagnostic
    // dump and the decision logic read the SAME value instead of asking OpenInputDesktop twice and
    // possibly getting two different answers within one poll.
    bool desktop_locked = false;

    // ★★ Desktop state captured when the lock begins, restored after the hand-back.
    //
    // WHAT THIS FIXES (user, 2026-10-25): "为什么你没做自动恢复声音输出设备这个". The RDP round trip
    // changes two things the person notices immediately and neither is restored by tscon:
    //   - the default playback endpoint (RDP redirects audio; on hand-back Windows re-picks the
    //     FIRST enumerated device instead of the one that was in use), and
    //   - the display mode (the RDP session runs at the client's size).
    //
    // ★ The snapshot MUST be taken while the PC is still locked but BEFORE an RDP session exists:
    //   once RDP has taken over, the audio endpoint is already the redirect and the display is
    //   already the remote size, so a later snapshot would faithfully save the wrong values.
    DesktopEnvironmentSnapshot desk_before_lock;
    bool desk_snapshot_valid = false;

    log_line("auto-tscon watching (only acts while the PC is locked)");

    for (;;) {
        if (stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) {
            log_line("auto-tscon stopping");
            return;
        }

        const auto now = std::chrono::steady_clock::now();

        // ★★★ DEBOUNCED lock state — computed FIRST, so the diagnostic dump below and the decision
        // logic further down both read one consistent answer.
        //
        // `desktop_is_locked()` asks OpenInputDesktop, and that answer FLAPS while an RDP session is
        // being established or handed back - the desktop is literally being re-parented. Measured
        // 2026-10-25 23:36:
        //
        //     23:36:10  state:locked   [proto=2]   <- RDP connected, correctly seen as locked
        //     23:36:12  state:unlocked [proto=2]   <- 2 s later it claimed UNLOCKED again
        //     23:36:27  state:locked   [proto=2]   <- and locked once more
        //
        // Every one of those transitions cleared first_seen/handled, so the 2-second settle timer
        // restarted and the hand-back fired up to 16 s late - or, if the flap landed at the wrong
        // moment, not at all until the user reconnected. The user's report: "重复测试有概率会不触发
        // 解锁，要退出RDP再进一次才成功".
        //
        // So the state may only change after being observed consistently for a few polls. A 6 s delay
        // before noticing a lock is harmless; a false "unlocked" in the middle of an RDP takeover
        // breaks the feature.
        {
            static bool stable_locked = false;
            static bool candidate_locked = false;
            static int candidate_polls = 0;
            const bool raw = desktop_is_locked();
            if (raw == candidate_locked) {
                if (candidate_polls < 3) ++candidate_polls;
            } else {
                candidate_locked = raw;
                candidate_polls = 1;
            }
            if (candidate_polls >= 3 && candidate_locked != stable_locked) {
                stable_locked = candidate_locked;
                log_line(std::string("lock state settled: ") +
                         (stable_locked ? "locked" : "unlocked"));
            }
            desktop_locked = stable_locked;
        }

        // ★ Periodic state dump so "it did nothing" can be explained after the fact. Logged only
        //   when the picture changes (or every 30 s) to keep the capture log readable - this loop
        //   runs every 2 seconds forever.
        {
            PWTS_SESSION_INFOW all = nullptr;
            DWORD count = 0;
            std::string snapshot;
            if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &all, &count)) {
                for (DWORD index = 0; index < count; ++index) {
                    const auto& session = all[index];
                    if (session.SessionId == 0) continue;
                    LPWSTR raw = nullptr;
                    DWORD raw_size = 0;
                    int protocol = -1;
                    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session.SessionId,
                                                    WTSClientProtocolType, &raw, &raw_size) &&
                        raw) {
                        protocol = *reinterpret_cast<const USHORT*>(raw);
                        WTSFreeMemory(raw);
                    }
                    snapshot += " [id=" + std::to_string(session.SessionId) +
                                " state=" + std::to_string(static_cast<int>(session.State)) +
                                " proto=" + std::to_string(protocol) + "]";
                }
                WTSFreeMemory(all);
            }
            static std::string last_snapshot;
            static std::string last_locked;
            const std::string current_locked = desktop_locked ? "locked" : "unlocked";
            if (snapshot != last_snapshot || current_locked != last_locked) {
                last_snapshot = snapshot;
                last_locked = current_locked;
                log_line("state:" + current_locked + snapshot);
            }
        }

        const auto candidates = remote_sessions();

        // Forget sessions that went away, so a reused id is not mistaken for one already handled.
        for (auto it = first_seen.begin(); it != first_seen.end();) {
            bool still_there = false;
            for (DWORD id : candidates) {
                if (id == it->first) { still_there = true; break; }
            }
            if (still_there) { ++it; }
            else { it = first_seen.erase(it); }
        }

        // ★★★ DEBOUNCED lock state.
        //
        // NOTE: the debounce block lives at the TOP of this loop (next to `now`), not here. It used
        // to be duplicated in both places during development; the copy here was removed because it
        // would have re-evaluated OpenInputDesktop a second time in the same poll and could disagree
        // with the value the diagnostic dump had already printed.

        if (!desktop_locked) {
            // ★ Nothing to do while the user is at the desktop. Clearing ALL per-attempt state here
            //   is what makes the feature work more than once.
            //
            //   BUG FOUND 2026-10-25 (user: "自动解锁只在第一次有效"): the first version cleared
            //   `first_seen` but NOT `handled`. Since an RDP take-over always reuses the SAME session
            //   id (1 on this machine), the second lock screen hit `if (handled.count(id) != 0)
            //   continue` forever - the log showed `proto=2` with no action at all.
            //
            //   `handled` therefore records "handled DURING THIS LOCK", which is exactly what the
            //   settle/retry logic needs. Unlocking ends the attempt, so the set is emptied.
            first_seen.clear();
            handled.clear();

            // ★★★ Take the snapshot WHILE UNLOCKED, not while locked.
            //
            //     Measured 2026-10-25 23:42: the snapshot taken at the lock screen logged
            //     "audio endpoint not readable yet" on every poll - while the PC is locked the audio
            //     endpoint cannot be queried at all (the endpoint is being torn down for the secure
            //     desktop). So a lock-time snapshot can never capture audio: the very half of the job
            //     that the user reported ("为什么你没做自动恢复声音输出设备这个").
            //
            //     The unlocked desktop is the only place the endpoint IS readable, and it holds
            //     whatever the person was actually using. So it is captured here, continuously, and
            //     the most recent good one is what gets restored after the next hand-back.
            //
            // ★ Refreshed only when the audio endpoint was really read: a snapshot without audio must
            //   never replace a good one (that was the 23:36:32 bug, where an empty snapshot
            //   "restored" nothing).
            {
                DesktopEnvironmentSnapshot candidate = capture_desktop_environment();
                if (candidate.audio_captured) {
                    const bool changed =
                        !desk_snapshot_valid ||
                        candidate.default_audio_endpoint != desk_before_lock.default_audio_endpoint;
                    if (changed) {
                        desk_before_lock = std::move(candidate);
                        desk_snapshot_valid = true;
                        log_line("desktop baseline updated: " +
                                 std::to_string(desk_before_lock.displays.size()) +
                                 " display(s), audio=" + desk_before_lock.default_audio_endpoint);
                    }
                }
            }
        } else {
            // ★ The baseline was captured while unlocked (see the other branch); nothing to sample
            //   here. The audio endpoint is NOT queryable at a lock screen - measured 2026-10-25
            //   23:42, every poll logged "audio endpoint not readable yet" - so a lock-time snapshot
            //   could never include audio.

            // Restores display modes + the default audio endpoint, and logs what changed.
            //
            // ★ Called right after a successful tscon: that is the first moment the desktop is back
            //   on the physical console and the values are meaningful again.
            const auto restore_after_handback = [&]() {
                if (!desk_snapshot_valid) {
                    log_line("no desktop baseline to restore (none captured while unlocked yet)");
                    return;
                }
                bool changed = false;
                const std::string summary = restore_desktop_environment(desk_before_lock, changed);
                log_line(std::string("desktop restore: ") + (changed ? "changed" : "unchanged") +
                         " - " + summary);
                desk_snapshot_valid = false;
            };

            // ★★★ TWO SHAPES OF "RDP IS CONNECTED", and both must be handled.
            //
            //   (a) A SEPARATE RDP session exists (session 2, 3, ...): the normal case on a machine
            //       whose console session stays where it is. `candidates` holds it.
            //
            //   (b) RDP has TAKEN OVER the console session itself (the usual case on this machine:
            //       exactly one session, id 1, and it is now an RDP session). There is no second
            //       session to find, so (a) alone never fires - which is what happened in the first
            //       test. The tell is `WTSGetActiveConsoleSessionId()` returning 0xFFFFFFFF while a
            //       session exists and reports protocol RDP.
            //
            //   In both cases the action is the same: `tscon <that session> /dest:console`.
            for (DWORD id : candidates) {
                if (handled.count(id) != 0) continue;
                const auto [it, inserted] = first_seen.emplace(id, now);
                if (inserted) {
                    log_line("RDP session " + std::to_string(id) +
                             " appeared while locked; waiting for it to settle");
                    continue;
                }
                if (now - it->second < kSettleTime) continue;

                log_line("RDP session " + std::to_string(id) +
                         " settled; handing it back to the console (tscon /dest:console)");
                if (hand_back_to_console(id)) {
                    log_line("RDP session " + std::to_string(id) +
                             " handed back; the physical monitor should now show the desktop");
                    handled.insert(id);
                    restore_after_handback();
                } else {
                    // Not marked handled: the next poll retries. tscon fails if the session is
                    // still being created, which is transient.
                    log_line("retrying session " + std::to_string(id) + " on the next poll");
                }
                // One at a time; a second RDP logon while this is happening is not expected and
                // would be handled on a later poll.
                break;
            }

            // Shape (b): the console itself is the RDP session.
            const DWORD console_id = WTSGetActiveConsoleSessionId();
            const DWORD taken_over = console_id == 0xFFFFFFFFu ? active_rdp_over_console() : 0;
            if (taken_over != 0 && handled.count(taken_over) == 0) {
                const auto [it, inserted] = first_seen.emplace(taken_over, now);
                if (inserted) {
                    log_line("RDP took over the console session (" + std::to_string(taken_over) +
                             "); waiting for it to settle");
                } else if (now - it->second >= kSettleTime) {
                    log_line("console session " + std::to_string(taken_over) +
                             " is an RDP session; handing it back (tscon /dest:console)");
                    if (hand_back_to_console(taken_over)) {
                        log_line("console session " + std::to_string(taken_over) +
                                 " handed back; the physical monitor should now show the desktop");
                        handled.insert(taken_over);
                    } else {
                        log_line("retrying console session " + std::to_string(taken_over) +
                                 " on the next poll");
                    }
                }
            }
        }

        std::this_thread::sleep_for(kPollInterval);
    }
}

}  // namespace remoe
