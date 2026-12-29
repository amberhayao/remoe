#pragma once

// Desktop-environment snapshot/restore for the RDP unlock path.
//
// WHY THIS EXISTS
// ---------------
// The remote unlock works by taking the session over with RDP and then handing it back to
// the physical console with `tscon <id> /dest:console` (see remoe-RDP远程解锁-实施方案.md).
// That round trip has two side effects the user reported on 2026-10-25 and asked to fix:
//
//   1. Resolution. An RDP session runs at the client's size; after tscon the console does
//      not always come back at the mode it had before (measured: went from 3440x1440@144
//      to whatever the RDP session used).
//   2. Default audio endpoint. RDP redirects audio to "Remote Audio"; when the session is
//      handed back the default playback device is re-picked, and Windows frequently picks
//      the FIRST enumerated endpoint instead of the one that was in use.
//
// Both are local, user-mode, and independent of whether remoe ever transmits audio (it does
// not - there is no audio pipeline in this project yet). This module only records what the
// desktop looked like and puts it back.
//
// ★ Deliberately narrow: it restores ONLY what differs. A restore that unconditionally
//   re-applies a mode would fight the user's own resolution changes, and re-applying an audio
//   endpoint when it is already correct is a needless (and audible) device switch.

#include <cstdint>
#include <string>
#include <vector>

namespace remoe {

struct DisplayModeSnapshot {
    std::wstring device_name;   // "\\\\.\\DISPLAY1"
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t refresh_hz = 0;
    bool captured = false;      // false = enumeration failed; skip this device on restore
};

struct DesktopEnvironmentSnapshot {
    std::vector<DisplayModeSnapshot> displays;
    // Audio endpoint id (stable across reboots, unlike the index). Empty = not captured.
    std::string default_audio_endpoint;
    bool audio_captured = false;
};

// Records the current mode of every attached display plus the default playback endpoint.
//
// Never throws: a failure just leaves the corresponding `captured` flag false so the restore
// skips it. Losing the snapshot must not be able to break the unlock.
DesktopEnvironmentSnapshot capture_desktop_environment();

// Puts back only the differences. Returns a human-readable summary for the log, and sets
// `changed` when at least one display or the audio endpoint was actually modified.
//
// Call this AFTER the session has been handed back to the console (i.e. after tscon), because
// before that the console's displays are not the ones being described.
std::string restore_desktop_environment(const DesktopEnvironmentSnapshot& snapshot, bool& changed);

// Convenience for the log: "3440x1440@144" style description of one display.
std::string describe_display_mode(const DisplayModeSnapshot& mode);

}  // namespace remoe
