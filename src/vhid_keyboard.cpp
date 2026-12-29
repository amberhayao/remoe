/*
 * User-mode side of the remoe virtual keyboard.
 *
 * ★ WHAT CHANGED, AND WHY THIS IS NOW A HID WRITE INSTEAD OF AN IOCTL
 * ----------------------------------------------------------------
 * The first implementation talked to a driver of our own that used the Virtual HID
 * Framework. That driver bugchecked the development machine twice and a test VM twice
 * (0x7E / 0xC0000005) and was abandoned.
 *
 * This version talks to VirtualInput (github.com/koharubiyori/VirtualInput, MIT), a KMDF
 * HID minidriver verified on this machine: it installs, the service runs with
 * CM_PROB_NONE, Windows enumerates six HID collections, and typing through it produced
 * real characters in a console window.
 *
 * The interface below did not change - open/available/tap - because the host only ever
 * wanted "send this key". Internally a keystroke is now one HID output report:
 *
 *     [0] report id 0x04  [1] modifiers  [2] reserved  [3..8] six key usages
 *
 * Why a HID *write* works even though a keyboard is an input device: VirtualInput's
 * driver (QueueManual.c, QueueManualSendReport) rewrites report id 0x04 to the keyboard
 * INPUT collection id 0x03 and completes a pending HID read request with it, which is how
 * the report enters the input system. The user-mode side therefore writes, and the driver
 * turns it into input.
 *
 * ★ Callers pass HID usage ids (Keyboard/Keypad page 0x07), not virtual-key codes and not
 *   scan codes.
 */

#include "vhid_keyboard.h"

#include <Windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <cfgmgr32.h>

#include <string>

namespace remoe {
namespace {

// The GUID VirtualInput's driver passes to WdfDeviceCreateDeviceInterface (Device.c:
// GUID_MOUSE_DEVICE_INTERFACE, despite the name it covers every collection).
constexpr GUID kVirtualInputInterface = {
    0x3e0cff6e, 0xf1b8, 0x470e, {0x9d, 0x71, 0xc3, 0x8d, 0x3d, 0xbc, 0x0c, 0x29}};

// The keyboard collection: user mode writes to report id 0x04 and the driver converts it
// to the keyboard INPUT collection 0x03.
constexpr const char* kKeyboardCollection = "Col04";

constexpr unsigned char kKeyboardOutputReportId = 0x04;
constexpr std::size_t kReportSize = 9;  // id + modifiers + reserved + six usages

// Case-insensitive substring search.
//
// The PnP manager lower-cases device interface paths (\?\hid#hidclass&col04#...) while
// the collection suffix is written "Col04", so a plain std::string::find never matches.
// Upstream compares toLower(path) against toLower(suffix); this does the same for the
// ASCII paths involved, without allocating.
bool contains_case_insensitive(const std::string& text, const std::string& needle) {
    if (needle.empty()) return true;
    if (text.size() < needle.size()) return false;
    const auto lower = [](char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    };
    for (std::size_t start = 0; start + needle.size() <= text.size(); ++start) {
        bool match = true;
        for (std::size_t offset = 0; offset < needle.size(); ++offset) {
            if (lower(text[start + offset]) != lower(needle[offset])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

std::string last_error_text(const char* operation) {
    const DWORD error = GetLastError();
    char buffer[256]{};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
                   buffer, sizeof(buffer), nullptr);
    std::string text(buffer);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return std::string(operation) + " failed (Win32 " + std::to_string(error) + "): " + text;
}

// Find the HID collection whose path contains the requested collection suffix.
//
// ★ The upstream helper (VirtualInput-Interface/device.cpp) walks the device tree and
//   calls malloc() without checking the result, then writes cbSize through the pointer.
//   When the required size is zero that is a null dereference - which is what crashed the
//   first probe on this machine. This walk keeps the same idea (match on the "ColNN"
//   suffix) but allocates into a std::string sized from the API's own answer, so there is
//   no unchecked pointer.
std::string find_collection(const char* suffix, std::string& error) {
    HDEVINFO set = SetupDiGetClassDevsA(&kVirtualInputInterface, nullptr, nullptr,
                                        DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) {
        error = last_error_text("SetupDiGetClassDevs");
        return {};
    }

    std::string result;
    GUID hid_guid{};
    HidD_GetHidGuid(&hid_guid);

    SP_DEVICE_INTERFACE_DATA bus_data{};
    bus_data.cbSize = sizeof(bus_data);
    for (DWORD index = 0; result.empty(); ++index) {
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &kVirtualInputInterface, index,
                                         &bus_data)) {
            break;
        }
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &bus_data, nullptr, 0, &required, nullptr);
        if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A)) continue;
        std::string buffer(required, '\0');
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_A>(&buffer[0]);
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        SP_DEVINFO_DATA bus_info{};
        bus_info.cbSize = sizeof(bus_info);
        if (!SetupDiGetDeviceInterfaceDetailA(set, &bus_data, detail, required, nullptr,
                                              &bus_info)) {
            continue;
        }

        DEVINST child = 0;
        if (CM_Get_Child(&child, bus_info.DevInst, 0) != CR_SUCCESS) continue;
        do {
            wchar_t child_id[MAX_DEVICE_ID_LEN]{};
            if (CM_Get_Device_IDW(child, child_id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) continue;
            char narrow_id[MAX_DEVICE_ID_LEN]{};
            WideCharToMultiByte(CP_ACP, 0, child_id, -1, narrow_id, sizeof(narrow_id), nullptr,
                                nullptr);

            HDEVINFO child_set = SetupDiGetClassDevsA(&hid_guid, narrow_id, nullptr,
                                                      DIGCF_DEVICEINTERFACE | DIGCF_PRESENT |
                                                          DIGCF_ALLCLASSES);
            if (child_set == INVALID_HANDLE_VALUE) continue;

            SP_DEVICE_INTERFACE_DATA child_data{};
            child_data.cbSize = sizeof(child_data);
            for (DWORD j = 0; SetupDiEnumDeviceInterfaces(child_set, nullptr, &hid_guid, j,
                                                          &child_data);
                 ++j) {
                DWORD child_required = 0;
                SetupDiGetDeviceInterfaceDetailA(child_set, &child_data, nullptr, 0,
                                                 &child_required, nullptr);
                if (child_required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A)) continue;
                std::string child_buffer(child_required, '\0');
                auto* child_detail =
                    reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_A>(&child_buffer[0]);
                child_detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
                if (!SetupDiGetDeviceInterfaceDetailA(child_set, &child_data, child_detail,
                                                      child_required, nullptr, nullptr)) {
                    continue;
                }
                const std::string path = child_detail->DevicePath;
                if (contains_case_insensitive(path, suffix)) {
                    result = path;
                    break;
                }
            }
            SetupDiDestroyDeviceInfoList(child_set);
            if (!result.empty()) break;
        } while (CM_Get_Sibling(&child, child, 0) == CR_SUCCESS);
    }

    SetupDiDestroyDeviceInfoList(set);
    if (result.empty()) {
        error = std::string("no HID collection containing '") + suffix +
                "' - is the VirtualInput driver installed and running?";
    }
    return result;
}

}  // namespace

VhidKeyboard::~VhidKeyboard() { close(); }

bool VhidKeyboard::open(std::string& error) {
    close();

    const std::string path = find_collection(kKeyboardCollection, error);
    if (path.empty()) return false;

    // GENERIC_WRITE only: the driver converts our output report into input, so this side
    // never reads from the device.
    HANDLE handle = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = last_error_text("CreateFile(keyboard collection)");
        return false;
    }
    handle_ = handle;
    return true;
}

void VhidKeyboard::close() {
    if (!handle_) return;
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
}

bool VhidKeyboard::available() {
    // Probing must not send anything: an availability check that types a character at the
    // lock screen would be worse than useless. Finding the collection is enough.
    std::string ignored;
    return !find_collection(kKeyboardCollection, ignored).empty();
}

bool VhidKeyboard::send_report(unsigned char modifiers, const unsigned char keys[6],
                               std::string& error) {
    if (!handle_) {
        error = "virtual keyboard is not open";
        return false;
    }

    unsigned char report[kReportSize];
    report[0] = kKeyboardOutputReportId;
    report[1] = modifiers;
    report[2] = 0;
    for (int index = 0; index < 6; ++index) report[3 + index] = keys[index];

    // HidD_SetOutputReport takes the report including its id byte.
    if (!HidD_SetOutputReport(static_cast<HANDLE>(handle_), report,
                              static_cast<ULONG>(kReportSize))) {
        error = last_error_text("HidD_SetOutputReport");
        return false;
    }
    return true;
}

bool VhidKeyboard::tap(unsigned char modifier, unsigned char usage, std::string& error) {
    // Press then release, exactly as VirtualInput's own Keyboard::type() does. A real
    // keyboard would hold the key longer, but the driver converts each report into a
    // complete input report, so a short pair is enough - and it is what the upstream
    // library does, which is the behaviour verified on this machine.
    const unsigned char down[6] = {usage, 0, 0, 0, 0, 0};
    const unsigned char up[6] = {0, 0, 0, 0, 0, 0};
    if (!send_report(modifier, down, error)) return false;
    // A short pause so the two reports cannot be coalesced by the HID stack.
    Sleep(12);
    return send_report(0, up, error);
}

}  // namespace remoe
