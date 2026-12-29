#pragma once

// User-mode access to the remoe virtual HID keyboard (driver/remoe_vhid.cpp).
//
// This exists because SendInput cannot reach the Winlogon desktop: Windows answers
// ERROR_ACCESS_DENIED for every form of the call, for every injection API, from every
// thread arrangement (measured 2026-10-23, see the driver's header comment). Reports
// submitted through this interface enter the input stack as HID traffic, below the
// check that refuses synthetic input, so the logon UI accepts them.
//
// ★ Callers pass HID usage ids (Keyboard/Keypad page 0x07), not virtual-key codes and
//   not scan codes. The client's wire format is scan codes; main.cpp maps them, because
//   that is where the wire format is understood.

#include <string>

// ★ No ../driver/remoe_vhid_ioctl.h any more: that header belonged to the abandoned VHF
//   driver (archived under driver/archive-abandoned-vhf/). This class now talks HID over
//   HidD_SetOutputReport, so nothing from that IOCTL interface is used - verified by grepping
//   for IOCTL_/RemoeVhid in both vhid_keyboard files: zero hits.

namespace remoe {

class VhidKeyboard {
public:
    VhidKeyboard() = default;
    ~VhidKeyboard();
    VhidKeyboard(const VhidKeyboard&) = delete;
    VhidKeyboard& operator=(const VhidKeyboard&) = delete;

    // Opens the keyboard collection. Returns false and fills `error` when the virtual
    // keyboard driver is not installed - the caller then stays on SendInput, which still
    // works on the ordinary desktop.
    bool open(std::string& error);

    // Is a collection currently open? Cheap; used to decide whether the secure-desktop path
    // is worth attempting at all.
    [[nodiscard]] bool is_open() const { return handle_ != nullptr; }

    // Stops the virtual keyboard and closes the handle. Safe to call twice.
    void close();

    // Does the driver's device exist? Does NOT publish a keyboard (see the note in the
    // implementation: a probe must not change state).
    static bool available();

    // One 8-byte boot report. `modifiers` is the HID bitmap (bit0 LCtrl .. bit7 RGUI).
    bool send_report(unsigned char modifiers, const unsigned char keys[6], std::string& error);

    // A complete keystroke: down report with `usage` in slot 1, empty up report.
    bool tap(unsigned char modifier, unsigned char usage, std::string& error);

private:
    void* handle_{nullptr};
};

}  // namespace remoe
