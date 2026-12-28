#if defined(REMOE_X264_HOST) || defined(REMOE_GDI_HARDWARE_HOST)
#define REMOE_GDI_CAPTURE_HOST 1
#include "gdi_capture.h"
#endif

#if defined(REMOE_X264_HOST)
#include "x264_encoder.h"
#elif defined(REMOE_GDI_HARDWARE_HOST)
#include "cpu_av1_encoder.h"
#else
#include "dd_capture_recovery.h"
#include "desktop_capture.h"
#include "host_display_panel.h"
#include "managed_virtual_display.h"
#include "video_encoder.h"
#include "virtual_display_fallback.h"
#endif
#include "adaptive_stream_controller.h"
#include "adaptive_resolution.h"
#include "clipboard.h"
#include "file_clipboard.h"
#include "confirmed_file_clipboard.h"
#include "host_clipboard_history.h"
#include "file_download.h"
#include "user_file_clipboard.h"
#include "encoded_video_frame.h"
#include "host_identity.h"
#include "protocol.h"
#include "text_input.h"
#include "webrtc_websocket_signaling.h"
#include "direct_connection.h"
#include "windows_service.h"
#include "windows_audio.h"
#include "input_desktop_thread.h"
#include "host_recovery.h"
#include "physical_display.h"
#include "session_displays.h"

#include <Windows.h>
#include <netfw.h>
#include <objbase.h>
#include <oleauto.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
std::atomic_bool g_running{true};
constexpr wchar_t kFirewallRuleName[] = L"remoe host WebRTC UDP";
constexpr long kFirewallProfiles = NET_FW_PROFILE2_DOMAIN |
                                   NET_FW_PROFILE2_PRIVATE |
                                   NET_FW_PROFILE2_PUBLIC;

// Lives on the serialized input desktop thread. Destroy it before switching
// desktops: SetThreadDesktop would otherwise fail while this HWND exists.
class FileClipboardUpdateWindow {
public:
    void start(const remoe::FileClipboardLog& log) {
        if (attempted_) return;
        attempted_ = true;
        window_ = CreateWindowExW(0, L"STATIC", L"remoe-clipboard-updates", 0,
                                  0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window_ || !AddClipboardFormatListener(window_)) {
            const DWORD error = GetLastError();
            if (window_) DestroyWindow(window_);
            window_ = nullptr;
            remoe::log_file_clipboard(log, "listener_failed", {}, error);
            return;
        }
        remoe::log_file_clipboard(log, "listener_started");
    }
    void stop() {
        if (window_) {
            RemoveClipboardFormatListener(window_);
            DestroyWindow(window_);
            window_ = nullptr;
        }
        attempted_ = false;
    }
    HWND window() const { return window_; }
    bool take_update() const {
        if (!window_) return false;
        MSG msg{};
        bool updated = false;
        // The notification is a dirty bit; only the current clipboard can be read.
        for (int i = 0; i < 32 && PeekMessageW(&msg, window_, WM_CLIPBOARDUPDATE,
                                               WM_CLIPBOARDUPDATE, PM_REMOVE); ++i) {
            updated |= msg.message == WM_CLIPBOARDUPDATE;
        }
        return updated;
    }
private:
    HWND window_ = nullptr;
    bool attempted_ = false;
};

bool send_clipboard_text(remoe::WebRtcTransport& transport, std::string_view text,
                         std::uint32_t sequence) {
    auto message = remoe::make_clipboard_message(text, sequence);
    return transport.send_binary(message);
}

std::optional<remoe::protocol::CursorState> query_cursor_state(
    std::int32_t output_left, std::int32_t output_top,
    std::uint32_t output_width, std::uint32_t output_height) {
    CURSORINFO cursor_info{sizeof(cursor_info)};
    if (!GetCursorInfo(&cursor_info) || output_width < 2 || output_height < 2) {
        return std::nullopt;
    }

    const std::int64_t relative_x = static_cast<std::int64_t>(cursor_info.ptScreenPos.x) -
        output_left;
    const std::int64_t relative_y = static_cast<std::int64_t>(cursor_info.ptScreenPos.y) -
        output_top;
    const bool inside_output = relative_x >= 0 && relative_y >= 0 &&
        relative_x < output_width && relative_y < output_height;

    remoe::protocol::CursorState state;
    if (inside_output) {
        state.flags |= remoe::protocol::kCursorInsideOutput;
    }
    if ((cursor_info.flags & CURSOR_SHOWING) != 0) {
        state.flags |= remoe::protocol::kCursorVisible;
    }
    const auto clamped_x = (std::clamp)(relative_x, std::int64_t{0},
                                         static_cast<std::int64_t>(output_width - 1));
    const auto clamped_y = (std::clamp)(relative_y, std::int64_t{0},
                                         static_cast<std::int64_t>(output_height - 1));
    state.x = static_cast<std::uint32_t>(clamped_x * 65535 / (output_width - 1));
    state.y = static_cast<std::uint32_t>(clamped_y * 65535 / (output_height - 1));
    return state;
}

bool send_cursor_state(remoe::WebRtcTransport& transport,
                       const remoe::protocol::CursorState& state) {
    return transport.send_binary(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(&state), sizeof(state)));
}

BOOL WINAPI console_handler(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT) {
        g_running = false;
        return TRUE;
    }
    return FALSE;
}

struct Options {
    std::optional<std::uint32_t> output;
    std::optional<std::uint32_t> physical_display;
    std::wstring panel_display_monitor_path;
    bool manage_vdd = false;
    std::wstring vdd_device;
    // Zero means the operator did not configure a server-side limit.
    std::uint32_t max_fps = 0;
    std::uint32_t max_bitrate_mbps = 0;
    std::string signaling_url;
    bool direct = false;
    std::string bind_address = "0.0.0.0";
    std::uint16_t port = 5000;
    std::string direct_key_file;
    bool repair = false;
    bool legacy_invite = false;
    bool check_encoder = false;
    bool clipboard_history = false;
    // Preserve the original behavior outside the interactive startup panel.
    bool send_system_audio = true;
    remoe::HostFileClipboardMode file_clipboard_mode = remoe::HostFileClipboardMode::Automatic;
};

struct StreamSettings {
    std::uint32_t fps = 60;
    std::uint32_t bitrate_bps = 20'000'000;
    std::uint32_t scale_percent = 100;
    remoe::protocol::VideoRateControl rate_control =
        remoe::protocol::VideoRateControl::Cbr;
    std::uint32_t quality = 28;
};

bool is_process_elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        throw std::runtime_error("OpenProcessToken failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(token);
    if (!ok) {
        throw std::runtime_error("GetTokenInformation failed, Win32 error " +
                                 std::to_string(error));
    }
    return elevation.TokenIsElevated != 0;
}

std::wstring current_executable_path() {
    std::vector<wchar_t> executable(32768);
    const DWORD size = GetModuleFileNameW(nullptr, executable.data(),
                                         static_cast<DWORD>(executable.size()));
    if (size == 0 || size == executable.size()) {
        throw std::runtime_error("GetModuleFileNameW failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    return std::wstring(executable.data(), size);
}

std::wstring quote_windows_argument(std::wstring_view argument) {
    if (argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(argument);
    }

    std::wstring quoted(1, L'\"');
    std::size_t backslashes = 0;
    for (wchar_t character : argument) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'\"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'\"');
            backslashes = 0;
        } else {
            quoted.append(backslashes, L'\\');
            backslashes = 0;
            quoted.push_back(character);
        }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'\"');
    return quoted;
}

std::vector<std::wstring> wide_command_line_arguments() {
    int argument_count = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    if (!arguments) {
        throw std::runtime_error("CommandLineToArgvW failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    std::vector<std::wstring> result;
    result.reserve(static_cast<std::size_t>(argument_count));
    for (int index = 0; index < argument_count; ++index) {
        result.emplace_back(arguments[index]);
    }
    LocalFree(arguments);
    return result;
}

bool has_argument(int argc, char** argv, std::string_view requested) {
    for (int index = 1; index < argc; ++index) {
        if (std::string_view(argv[index]) == requested) return true;
    }
    return false;
}

std::vector<std::wstring> service_worker_arguments() {
    const auto arguments = wide_command_line_arguments();
    std::vector<std::wstring> result;
    for (std::size_t index = 1; index < arguments.size(); ++index) {
        const std::wstring_view argument(arguments[index]);
        if (argument == L"--admin" || argument == L"--install-service" ||
            argument == L"--uninstall-service" || argument == L"--service" ||
            argument == L"--system-worker") {
            continue;
        }
        if (argument == L"--service-stop-event") {
            if (++index >= arguments.size()) {
                throw std::runtime_error("missing value after --service-stop-event");
            }
            continue;
        }
        result.push_back(arguments[index]);
    }
    return result;
}

std::optional<std::wstring> service_stop_event_argument() {
    const auto arguments = wide_command_line_arguments();
    for (std::size_t index = 1; index < arguments.size(); ++index) {
        if (arguments[index] != L"--service-stop-event") continue;
        if (++index >= arguments.size()) {
            throw std::runtime_error("missing value after --service-stop-event");
        }
        return arguments[index];
    }
    return std::nullopt;
}

// Returns true in the original process after it successfully launches an elevated child.
bool relaunch_as_admin_if_requested() {
    int argument_count = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    if (!arguments) {
        throw std::runtime_error("CommandLineToArgvW failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }

    bool requested = false;
    std::wstring parameters;
    for (int i = 1; i < argument_count; ++i) {
        const std::wstring_view argument(arguments[i]);
        if (argument == L"--admin") {
            requested = true;
            continue;
        }
        if (argument == L"--install-service" || argument == L"--uninstall-service") {
            requested = true;
        }
        if (!parameters.empty()) parameters.push_back(L' ');
        parameters += quote_windows_argument(arguments[i]);
    }
    LocalFree(arguments);

    if (!requested || is_process_elevated()) return false;

    const std::wstring executable = current_executable_path();

    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = executable.c_str();
    execute.lpParameters = parameters.c_str();
    execute.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED) {
            throw std::runtime_error("administrator request was cancelled");
        }
        throw std::runtime_error("ShellExecuteExW(runas) failed, Win32 error " +
                                 std::to_string(error));
    }
    if (execute.hProcess) CloseHandle(execute.hProcess);
    return true;
}

class ComInitialization {
public:
    ComInitialization() {
        status_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(status_) && status_ != RPC_E_CHANGED_MODE) {
            throw std::runtime_error("CoInitializeEx failed, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status_)));
        }
    }
    ~ComInitialization() {
        if (SUCCEEDED(status_)) CoUninitialize();
    }

private:
    HRESULT status_ = E_FAIL;
};

class ScopedBstr {
public:
    ScopedBstr() = default;
    explicit ScopedBstr(const wchar_t* value) : value_(SysAllocString(value)) {
        if (!value_) throw std::bad_alloc();
    }
    ~ScopedBstr() { SysFreeString(value_); }
    ScopedBstr(const ScopedBstr&) = delete;
    ScopedBstr& operator=(const ScopedBstr&) = delete;

    [[nodiscard]] BSTR get() const noexcept { return value_; }
    [[nodiscard]] BSTR* put() noexcept {
        SysFreeString(value_);
        value_ = nullptr;
        return &value_;
    }

private:
    BSTR value_ = nullptr;
};

Microsoft::WRL::ComPtr<INetFwPolicy2> firewall_policy() {
    Microsoft::WRL::ComPtr<INetFwPolicy2> policy;
    const HRESULT status = CoCreateInstance(__uuidof(NetFwPolicy2), nullptr,
                                            CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&policy));
    if (FAILED(status)) {
        throw std::runtime_error("Unable to access Windows Firewall policy, HRESULT " +
                                 std::to_string(static_cast<unsigned long>(status)));
    }
    return policy;
}

bool firewall_rule_is_current() {
    ComInitialization com;
    const auto policy = firewall_policy();
    Microsoft::WRL::ComPtr<INetFwRules> rules;
    if (FAILED(policy->get_Rules(&rules))) return false;

    const ScopedBstr name(kFirewallRuleName);
    Microsoft::WRL::ComPtr<INetFwRule> rule;
    if (FAILED(rules->Item(name.get(), rule.GetAddressOf())) || !rule) return false;

    ScopedBstr application;
    NET_FW_RULE_DIRECTION direction{};
    NET_FW_ACTION action{};
    long protocol = 0;
    long profiles = 0;
    VARIANT_BOOL enabled = VARIANT_FALSE;
    const bool valid =
        SUCCEEDED(rule->get_ApplicationName(application.put())) &&
        SUCCEEDED(rule->get_Direction(&direction)) &&
        SUCCEEDED(rule->get_Action(&action)) &&
        SUCCEEDED(rule->get_Protocol(&protocol)) &&
        SUCCEEDED(rule->get_Profiles(&profiles)) &&
        SUCCEEDED(rule->get_Enabled(&enabled));
    const std::wstring executable = current_executable_path();
    return valid && application.get() &&
        _wcsicmp(application.get(), executable.c_str()) == 0 &&
        direction == NET_FW_RULE_DIR_IN && action == NET_FW_ACTION_ALLOW &&
        protocol == NET_FW_IP_PROTOCOL_UDP &&
        (profiles & kFirewallProfiles) == kFirewallProfiles &&
        enabled == VARIANT_TRUE;
}

int install_firewall_rule() {
    try {
        if (!is_process_elevated()) {
            throw std::runtime_error(
                "firewall rule installation requires administrator privileges");
        }
        ComInitialization com;
        const auto policy = firewall_policy();
        Microsoft::WRL::ComPtr<INetFwRules> rules;
        HRESULT status = policy->get_Rules(&rules);
        if (FAILED(status)) {
            throw std::runtime_error("INetFwPolicy2::get_Rules failed, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status)));
        }

        const ScopedBstr name(kFirewallRuleName);
        // Replace a disabled or stale rule left after moving the executable.
        (void)rules->Remove(name.get());

        Microsoft::WRL::ComPtr<INetFwRule> rule;
        status = CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&rule));
        if (FAILED(status)) {
            throw std::runtime_error("Unable to create Windows Firewall rule, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status)));
        }

        const std::wstring executable = current_executable_path();
        const ScopedBstr application(executable.c_str());
        const ScopedBstr description(
            L"Allows inbound WebRTC ICE/DTLS/SCTP UDP traffic for remoe host.");
        status = rule->put_Name(name.get());
        if (SUCCEEDED(status)) status = rule->put_Description(description.get());
        if (SUCCEEDED(status)) status = rule->put_ApplicationName(application.get());
        if (SUCCEEDED(status)) status = rule->put_Protocol(NET_FW_IP_PROTOCOL_UDP);
        if (SUCCEEDED(status)) status = rule->put_Direction(NET_FW_RULE_DIR_IN);
        if (SUCCEEDED(status)) status = rule->put_Action(NET_FW_ACTION_ALLOW);
        if (SUCCEEDED(status)) status = rule->put_Profiles(kFirewallProfiles);
        if (SUCCEEDED(status)) status = rule->put_EdgeTraversal(VARIANT_TRUE);
        if (SUCCEEDED(status)) status = rule->put_Enabled(VARIANT_TRUE);
        if (SUCCEEDED(status)) status = rules->Add(rule.Get());
        if (FAILED(status)) {
            throw std::runtime_error("Adding Windows Firewall rule failed, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status)));
        }
        std::cout << "Windows Firewall rule installed for remoe_host UDP\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Firewall setup error: " << error.what() << '\n';
        return 1;
    }
}

void ensure_firewall_rule() {
    if (firewall_rule_is_current()) return;

    std::cout << "WebRTC UDP firewall rule is missing; requesting administrator permission...\n"
              << std::flush;
    if (is_process_elevated()) {
        if (install_firewall_rule() != 0 || !firewall_rule_is_current()) {
            throw std::runtime_error("Windows Firewall rule installation failed");
        }
        return;
    }
    const std::wstring executable = current_executable_path();
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = executable.c_str();
    execute.lpParameters = L"--install-firewall-rule";
    execute.nShow = SW_HIDE;
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED) {
            throw std::runtime_error("Windows Firewall permission was cancelled");
        }
        throw std::runtime_error("Unable to launch firewall setup, Win32 error " +
                                 std::to_string(error));
    }
    if (!execute.hProcess) {
        throw std::runtime_error("Windows Firewall setup process did not start");
    }
    WaitForSingleObject(execute.hProcess, INFINITE);
    DWORD exit_code = 1;
    const BOOL got_exit_code = GetExitCodeProcess(execute.hProcess, &exit_code);
    CloseHandle(execute.hProcess);
    if (!got_exit_code || exit_code != 0) {
        throw std::runtime_error("Windows Firewall rule installation failed");
    }
    if (!firewall_rule_is_current()) {
        throw std::runtime_error("Windows Firewall rule was not installed correctly");
    }
    std::cout << "WebRTC UDP firewall rule is ready\n";
}

std::uint32_t parse_u32(std::string_view text, std::string_view name, std::uint32_t min,
                        std::uint32_t max) {
    std::size_t used = 0;
    unsigned long value = 0;
    try {
        value = std::stoul(std::string(text), &used, 10);
    } catch (...) {
        throw std::runtime_error("invalid value for " + std::string(name));
    }
    if (used != text.size() || value < min || value > max) {
        throw std::runtime_error("value for " + std::string(name) + " is out of range");
    }
    return static_cast<std::uint32_t>(value);
}

void print_help() {
#if defined(REMOE_X264_HOST)
    constexpr const char* description =
        "remoe_host_x264 - Windows GDI software H.264 streaming host\n\n";
    constexpr const char* executable = "remoe_host_x264";
#elif defined(REMOE_GDI_HARDWARE_HOST)
    constexpr const char* description =
        "remoe_host_gdi - Windows GDI hardware streaming host (NVENC)\n\n";
    constexpr const char* executable = "remoe_host_gdi";
#else
    constexpr const char* description =
        "remoe_host - Windows desktop hardware AV1 streaming host\n\n";
    constexpr const char* executable = "remoe_host";
#endif
    std::cout <<
        description <<
        "Usage: " << executable << " [options]\n"
        "  --output <index>   Legacy backend-specific desktop output index (default: 0)\n"
        "  --list-displays    List active physical displays and exit; read-only, use alone\n"
        "  --manage-vdd       DD automatic mode: manage the already installed virtual adapter\n"
        "  --vdd-device <id>  Full Windows PnP instance ID of that virtual adapter\n"
        "  --display <index>  Select a physical display from that list instead of --output\n"
        "                     List again after a display topology change\n"
#if !defined(REMOE_GDI_CAPTURE_HOST)
        "  --display-panel   Open startup display settings before an interactive launch\n"
#endif
        "  --max-fps <1-240>  Optional maximum client frame rate (default: unlimited)\n"
        "  --max-bitrate <Mbps> Optional maximum client bitrate (default: unlimited)\n"
        "  --signal-url <ws(s)://...> WebSocket signaling URL (account mode)\n"
        "  --direct           Direct IP mode; no account, DNS, SNI or public STUN\n"
        "  --bind <IP>        Direct listen address (default: 0.0.0.0, also IPv6)\n"
        "  --port <1-65535>   Direct TLS signaling port (default: 5000)\n"
        "  --direct-key-file <path> Required 64-hex PSK file in direct mode\n"
        "  --repair           Rebind this Host to an account and rotate its credential\n"
        "  --legacy-invite    Print an anonymous invite for the native client\n"
        "  --check-encoder    Encode one test frame and exit (no signaling required)\n"
        "  --clipboard-history Record encrypted local text history for on-request sharing (not a service option)\n"
        "  --fps/--bitrate    Compatibility aliases for the two limits above\n"
        "  --admin            Relaunch with administrator privileges\n"
        "  --install-service  Install/start an automatic LocalSystem Host service\n"
        "  --uninstall-service Stop and remove the LocalSystem Host service\n"
        "  --help             Show this help\n";
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_help();
            std::exit(0);
        }
        if (arg == "--admin" || arg == "--install-service" ||
            arg == "--uninstall-service" || arg == "--service" ||
            arg == "--system-worker") {
            continue; // Consumed by the process/service bootstrap.
        }
        if (arg == "--service-stop-event") {
            if (++i >= argc) throw std::runtime_error("missing value after " + std::string(arg));
            continue;
        }
        if (arg == "--display-panel") continue; // Consumed by the startup UI.
        if (arg == "--manage-vdd") { options.manage_vdd = true; continue; }
        if (arg == "--direct") { options.direct = true; continue; }
        if (arg == "--clipboard-history") { options.clipboard_history = true; continue; }
        if (arg == "--repair") {
            options.repair = true;
            continue;
        }
        if (arg == "--legacy-invite") {
            options.legacy_invite = true;
            continue;
        }
        if (arg == "--check-encoder") {
            options.check_encoder = true;
            continue;
        }
        if (i + 1 >= argc) throw std::runtime_error("missing value after " + std::string(arg));
        const std::string_view value(argv[++i]);
        if (arg == "--output") options.output = parse_u32(value, arg, 0, 63);
        else if (arg == "--display") options.physical_display = remoe::parse_physical_display_index(value);
        else if (arg == "--vdd-device") options.vdd_device.assign(value.begin(), value.end());
        else if (arg == "--max-fps" || arg == "--fps") {
            options.max_fps = parse_u32(value, arg, 1, 240);
        } else if (arg == "--max-bitrate" || arg == "--bitrate") {
            options.max_bitrate_mbps = parse_u32(value, arg, 1, 1000);
        } else if (arg == "--signal-url") options.signaling_url = value;
        else if (arg == "--bind") options.bind_address = value;
        else if (arg == "--port") options.port = static_cast<std::uint16_t>(parse_u32(value, arg, 1, 65535));
        else if (arg == "--direct-key-file") options.direct_key_file = value;
        else throw std::runtime_error("unknown option: " + std::string(arg));
    }
    if (options.manage_vdd != !options.vdd_device.empty() ||
        (options.manage_vdd && !remoe::virtual_display_instance(options.vdd_device))) {
        throw std::runtime_error("--manage-vdd requires --vdd-device with a full ROOT/SWD device instance ID");
    }
#if defined(REMOE_GDI_CAPTURE_HOST)
    if (options.manage_vdd) throw std::runtime_error("--manage-vdd requires the Desktop Duplication host");
#endif
    if (options.manage_vdd && (options.output || options.physical_display || options.check_encoder)) {
        throw std::runtime_error("--manage-vdd requires automatic display selection without --check-encoder");
    }
    if (options.output && options.physical_display) {
        throw std::runtime_error("--display cannot be combined with --output");
    }
    if (options.direct) {
        if (!options.signaling_url.empty() || options.repair || options.legacy_invite || options.check_encoder) {
            throw std::runtime_error("--direct cannot be combined with signaling/account/encoder options");
        }
        if (options.direct_key_file.empty()) throw std::runtime_error("--direct requires --direct-key-file");
        if (!remoe::valid_direct_ip(options.bind_address)) throw std::runtime_error("--bind must be a numeric IP");
    } else if (!options.direct_key_file.empty() || options.bind_address != "0.0.0.0" || options.port != 5000) {
        throw std::runtime_error("--bind/--port/--direct-key-file require --direct");
    }
    if (options.signaling_url.empty() && !options.check_encoder && !options.direct) {
        throw std::runtime_error("--signal-url is required");
    }
    if (options.repair && options.legacy_invite) {
        throw std::runtime_error("--repair cannot be combined with --legacy-invite");
    }
    return options;
}

int print_physical_displays() {
    const auto displays = remoe::enumerate_physical_displays();
    if (displays.empty()) std::wcout << L"No active physical displays were identified.\n";
    for (std::size_t index = 0; index < displays.size(); ++index) {
        const auto& display = displays[index];
        std::wcout << L"  --display " << index << L"   " << display.source_name;
        if (!display.friendly_name.empty()) std::wcout << L"   " << display.friendly_name;
        std::wcout << L'\n';
    }
    return 0;
}

enum class VideoSendResult { Sent, Dropped, Failed };

VideoSendResult send_packet(remoe::WebRtcTransport& transport,
                            const remoe::EncodedVideoFrame& packet,
                            std::uint64_t timestamp_us) {
    const std::span<const std::uint8_t> encoded_video(packet.data);
    if (encoded_video.empty()) {
        return VideoSendResult::Failed;
    }
    return transport.send_video_frame(encoded_video, timestamp_us)
        ? VideoSendResult::Sent : VideoSendResult::Failed;
}

VideoSendResult send_webcodecs_packet(remoe::WebRtcTransport& transport,
                                      const remoe::EncodedVideoFrame& packet,
                                      std::uint64_t frame_number,
                                      std::uint64_t timestamp_us,
                                      std::size_t maximum_buffered_bytes) {
    const std::span<const std::uint8_t> encoded_video(packet.data);
    if (encoded_video.empty() ||
        encoded_video.size() > (std::numeric_limits<std::uint32_t>::max)()) {
        return VideoSendResult::Failed;
    }
    if (transport.video_buffered_amount() > maximum_buffered_bytes) {
        return VideoSendResult::Dropped;
    }

    remoe::protocol::VideoChunkHeader header;
    header.frame_size = static_cast<std::uint32_t>(encoded_video.size());
    header.frame_number = frame_number;
    header.timestamp_us = timestamp_us;
    if (packet.key_frame) header.flags |= remoe::protocol::kFrameKey;
    std::vector<std::uint8_t> message(
        sizeof(header) + remoe::protocol::kVideoChunkPayloadSize);
    for (std::size_t offset = 0; offset < encoded_video.size();
         offset += remoe::protocol::kVideoChunkPayloadSize) {
        const std::size_t chunk_size = (std::min)(
            remoe::protocol::kVideoChunkPayloadSize, encoded_video.size() - offset);
        header.chunk_offset = static_cast<std::uint32_t>(offset);
        std::memcpy(message.data(), &header, sizeof(header));
        std::memcpy(message.data() + sizeof(header), encoded_video.data() + offset,
                    chunk_size);
        if (!transport.send_video_binary(std::span<const std::uint8_t>(
                message.data(), sizeof(header) + chunk_size))) {
            return VideoSendResult::Failed;
        }
    }
    return VideoSendResult::Sent;
}

bool validate_client_settings(const remoe::protocol::ClientConfig& request,
                              const Options& options, StreamSettings& settings) {
    const bool cbr = request.rate_control == remoe::protocol::VideoRateControl::Cbr;
    const bool fixed_quality =
        request.rate_control == remoe::protocol::VideoRateControl::FixedQuality;
    if (request.magic != remoe::protocol::kClientConfigMagic ||
        request.version != remoe::protocol::kVersion ||
        request.header_size != sizeof(request) || request.fps_den != 1 ||
        (request.flags & ~(remoe::protocol::kClientClipboardText |
                           remoe::protocol::kClientStreamStatus |
                           remoe::protocol::kClientLowLatencyVideo |
                           remoe::protocol::kClientCursorState |
                           remoe::protocol::kClientTextInput |
                           remoe::protocol::kClientClipboardFile)) != 0 ||
        request.fps_num == 0 || request.fps_num > 240 ||
        request.scale_percent < 10 || request.scale_percent > 100 ||
        (options.max_fps != 0 && request.fps_num > options.max_fps) ||
        (!cbr && !fixed_quality) ||
        (cbr && (request.bitrate_bps < 1'000'000u ||
                 request.bitrate_bps > 1'000'000'000u)) ||
        (fixed_quality && (request.bitrate_bps < 1'000'000u ||
                           request.bitrate_bps > 1'000'000'000u ||
                           request.quality < 1 || request.quality > 51)) ||
        (cbr && request.quality != 0) ||
#if defined(REMOE_X264_HOST)
        !cbr || request.bitrate_bps > 50'000'000u ||
#endif
        (options.max_bitrate_mbps != 0 &&
         request.bitrate_bps > options.max_bitrate_mbps * 1'000'000u)) {
        return false;
    }
    settings.fps = request.fps_num;
    settings.bitrate_bps = request.bitrate_bps;
    settings.scale_percent = request.scale_percent;
    settings.rate_control = request.rate_control;
    settings.quality = request.quality;
    return true;
}

std::uint32_t scaled_dimension(std::uint32_t source, std::uint32_t percent) {
    std::uint32_t scaled = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(source) * percent / 100);
    scaled = (std::max)(scaled, 2u);
    return scaled & ~1u;
}

DWORD mouse_button_flag(remoe::protocol::InputType type, bool release) {
    using remoe::protocol::InputType;
    switch (type) {
    case InputType::MouseLeft: return release ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
    case InputType::MouseRight: return release ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_RIGHTDOWN;
    case InputType::MouseMiddle: return release ? MOUSEEVENTF_MIDDLEUP : MOUSEEVENTF_MIDDLEDOWN;
    case InputType::MouseX1:
    case InputType::MouseX2: return release ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN;
    default: return 0;
    }
}

void report_input_result(const char* kind, UINT sent, UINT requested, DWORD error,
                         bool& warning_shown) {
    if (sent == requested) {
        if (warning_shown) std::fprintf(stderr, "Remote input injection accepted again.\n");
        warning_shown = false;
        return;
    }
    if (warning_shown) return;
    wchar_t desktop[256]{};
    DWORD needed = 0;
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                              desktop, sizeof(desktop), &needed);
    std::fprintf(stderr,
        "Warning: remote %s injection rejected; sent=%u/%u; Win32=%lu; desktop=%ls; thread=%lu. "
        "Win32=0 does not rule out desktop-access/UIPI blocking.\n",
        kind, sent, requested, error, desktop, GetCurrentThreadId());
    warning_shown = true;
}

bool inject_input_event(const remoe::protocol::InputEvent& event,
                        std::int32_t output_left, std::int32_t output_top,
                        std::uint32_t output_width, std::uint32_t output_height,
                        std::unordered_set<std::uint32_t>& pressed_keys,
                        std::unordered_set<remoe::protocol::InputType>& pressed_buttons,
                        bool& injection_warning_shown) {
    using remoe::protocol::InputType;
    INPUT input{};
    const bool release = (event.flags & remoe::protocol::kInputRelease) != 0;
    if (event.type == InputType::MouseMove) {
        if (event.flags != 0 || event.value1 < 0 || event.value1 > 65535 ||
            event.value2 < 0 || event.value2 > 65535) return false;
        const std::int64_t desktop_x = output_left +
            static_cast<std::int64_t>(event.value1) * (output_width - 1) / 65535;
        const std::int64_t desktop_y = output_top +
            static_cast<std::int64_t>(event.value2) * (output_height - 1) / 65535;
        const int virtual_left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtual_top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtual_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int virtual_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (virtual_width <= 1 || virtual_height <= 1) return false;
        input.type = INPUT_MOUSE;
        input.mi.dx = static_cast<LONG>((desktop_x - virtual_left) * 65535 / (virtual_width - 1));
        input.mi.dy = static_cast<LONG>((desktop_y - virtual_top) * 65535 / (virtual_height - 1));
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    } else if (event.type == InputType::MouseMoveRelative) {
        if (event.flags != 0 || event.value1 < -32768 || event.value1 > 32767 ||
            event.value2 < -32768 || event.value2 > 32767) return false;
        input.type = INPUT_MOUSE;
        input.mi.dx = event.value1;
        input.mi.dy = event.value2;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
    } else if (event.type >= InputType::MouseLeft && event.type <= InputType::MouseX2) {
        if ((event.flags & ~remoe::protocol::kInputRelease) != 0) return false;
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = mouse_button_flag(event.type, release);
        if (event.type == InputType::MouseX1) input.mi.mouseData = XBUTTON1;
        if (event.type == InputType::MouseX2) input.mi.mouseData = XBUTTON2;
        if (release) pressed_buttons.erase(event.type);
        else pressed_buttons.insert(event.type);
    } else if (event.type == InputType::MouseWheel ||
               event.type == InputType::MouseHorizontalWheel) {
        if (event.flags != 0 || event.value1 < -32768 || event.value1 > 32767) return false;
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = event.type == InputType::MouseWheel ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        input.mi.mouseData = static_cast<DWORD>(event.value1);
    } else if (event.type == InputType::Keyboard) {
        if ((event.flags & ~(remoe::protocol::kInputRelease |
                             remoe::protocol::kInputExtendedKey)) != 0 ||
            event.value1 <= 0 || event.value1 > 0x1FF) return false;
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = static_cast<WORD>(event.value1);
        input.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (release) input.ki.dwFlags |= KEYEVENTF_KEYUP;
        if (event.flags & remoe::protocol::kInputExtendedKey) {
            input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        const std::uint32_t key = static_cast<std::uint32_t>(event.value1) |
            ((event.flags & remoe::protocol::kInputExtendedKey) ? 0x10000u : 0u);
        if (release) pressed_keys.erase(key);
        else pressed_keys.insert(key);
    } else {
        return false;
    }
    input.mi.dwExtraInfo = static_cast<ULONG_PTR>(
        remoe::protocol::kInjectedInputMarker);
    SetLastError(ERROR_SUCCESS);
    const UINT sent = SendInput(1, &input, sizeof(input));
    const DWORD error = GetLastError();
    report_input_result("key/mouse", sent, 1, error, injection_warning_shown);
    return true;
}

void release_remote_inputs(std::unordered_set<std::uint32_t>& pressed_keys,
                           std::unordered_set<remoe::protocol::InputType>& pressed_buttons) {
    std::vector<INPUT> inputs;
    inputs.reserve(pressed_keys.size() + pressed_buttons.size());
    for (std::uint32_t key : pressed_keys) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = static_cast<WORD>(key & 0xFFFFu);
        input.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        input.ki.dwExtraInfo = static_cast<ULONG_PTR>(
            remoe::protocol::kInjectedInputMarker);
        if (key & 0x10000u) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        inputs.push_back(input);
    }
    for (auto button : pressed_buttons) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = mouse_button_flag(button, true);
        input.mi.dwExtraInfo = static_cast<ULONG_PTR>(
            remoe::protocol::kInjectedInputMarker);
        if (button == remoe::protocol::InputType::MouseX1) input.mi.mouseData = XBUTTON1;
        if (button == remoe::protocol::InputType::MouseX2) input.mi.mouseData = XBUTTON2;
        inputs.push_back(input);
    }
    if (!inputs.empty()) SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    pressed_keys.clear();
    pressed_buttons.clear();
}

int run(const Options& options) {
    SetConsoleCtrlHandler(console_handler, TRUE);
    const std::uint32_t output = options.output.value_or(0);
    std::wstring physical_monitor_path = options.panel_display_monitor_path;
    if (physical_monitor_path.empty() && options.physical_display) {
        const auto displays = remoe::enumerate_physical_displays();
        physical_monitor_path = remoe::select_physical_display(displays, *options.physical_display).monitor_path;
    }
#if defined(REMOE_GDI_CAPTURE_HOST)
#if defined(REMOE_GDI_HARDWARE_HOST)
    std::cout << "remoe_host_gdi " << REMOE_VERSION << " (protocol v"
#else
    std::cout << "remoe_host_x264 " << REMOE_VERSION << " (protocol v"
#endif
              << remoe::protocol::kVersion << ")\n";
    remoe::GdiCapture initial_capture(output, physical_monitor_path);
    auto* capture = &initial_capture;
#else
    std::cout << "remoe_host " << REMOE_VERSION << " (protocol v"
              << remoe::protocol::kVersion << ")\n";
    const bool display_locked = options.output.has_value() || options.physical_display.has_value() ||
                                !options.panel_display_monitor_path.empty();
    const std::wstring vdd_instance = options.manage_vdd && !display_locked && is_process_elevated()
        ? options.vdd_device : std::wstring{};
    remoe::ManagedVirtualDisplay headless_vdd(vdd_instance);
    std::unique_ptr<remoe::DesktopCapture> initial_capture;
    try {
        initial_capture = std::make_unique<remoe::DesktopCapture>(output, physical_monitor_path);
    } catch (const std::exception&) {
        if (!headless_vdd.available() || !remoe::enumerate_physical_displays().empty() || !headless_vdd.enable()) throw;
        const auto deadline = Clock::now() + std::chrono::seconds(4);
        while (g_running && Clock::now() < deadline) {
            if (const auto target = headless_vdd.active()) {
                initial_capture = std::make_unique<remoe::DesktopCapture>(output, target->monitor_path, vdd_instance);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!initial_capture) throw;
    }
    if (options.manage_vdd && !headless_vdd.available()) {
        std::cerr << "Virtual display management unavailable: specify an installed indirect display adapter and run with existing permission.\n";
    }
    auto* capture = initial_capture.get();
#endif
    if (options.check_encoder) {
        const std::uint32_t width = scaled_dimension(capture->width(), 100);
        const std::uint32_t height = scaled_dimension(capture->height(), 100);
#if defined(REMOE_X264_HOST)
        auto encoder = remoe::create_x264_h264_encoder(width, height, 30, 8'000'000);
        if (capture->acquire_frame(std::chrono::milliseconds(250)) != remoe::CaptureResult::Frame) {
            throw std::runtime_error("GDI desktop capture failed during H.264 check");
        }
        auto frames = encoder->encode(
            std::span<const std::uint8_t>(
                capture->pixels(), static_cast<std::size_t>(capture->stride()) * capture->height()),
            capture->width(), capture->height(), capture->stride(), true);
        if (frames.empty()) frames = encoder->drain();
        if (frames.empty() || frames.front().data.empty()) {
            throw std::runtime_error("x264 produced no H.264 test frame");
        }
        if (!encoder->reconfigure_bitrate(4'000'000)) {
            throw std::runtime_error("x264 rejected runtime bitrate reconfiguration");
        }
        std::cout << "H.264 encoder check passed: " << frames.front().data.size()
                  << " bytes, " << (frames.front().key_frame ? "key frame" : "frame")
                  << "; runtime bitrate update passed\n";
        return 0;
#elif defined(REMOE_GDI_HARDWARE_HOST)
        if (capture->acquire_frame(std::chrono::milliseconds(250)) != remoe::CaptureResult::Frame) {
            throw std::runtime_error("GDI desktop capture failed during the encoder check");
        }
        const std::span<const std::uint8_t> bgra(
            capture->pixels(), static_cast<std::size_t>(capture->stride()) * capture->height());
        unsigned passed = 0;
        for (const auto codec : {remoe::VideoCodec::AV1, remoe::VideoCodec::H265, remoe::VideoCodec::H264}) {
            try {
                auto encoder = remoe::create_cpu_video_encoder(codec, width, height, 30, 8'000'000);
                auto frames = encoder->encode(bgra, capture->width(), capture->height(), capture->stride(), true);
                if (frames.empty()) frames = encoder->drain();
                if (frames.empty() || frames.front().data.empty()) {
                    throw std::runtime_error("produced no test frame");
                }
                if (!encoder->reconfigure_bitrate(10'000'000)) {
                    throw std::runtime_error("rejected runtime bitrate reconfiguration");
                }
                std::cout << remoe::video_codec_name(codec) << " encoder check passed: "
                          << frames.front().data.size() << " bytes; runtime bitrate update passed\n";
                ++passed;
            } catch (const std::exception& error) {
                std::cerr << remoe::video_codec_name(codec) << " encoder check skipped: " << error.what() << '\n';
            }
        }
        if (!passed) throw std::runtime_error("no GDI NVENC encoder passed the check");
        return 0;
#else
        auto encoder = remoe::create_preferred_av1_encoder(
            capture->device(), width, height, 60, 20'000'000);
        capture->use_device(encoder->device());
        auto result = remoe::CaptureResult::NoFrame;
        for (int attempt = 0; attempt < 10; ++attempt) {
            ID3D11Texture2D* texture = encoder->input_texture();
            result = capture->acquire_frame(texture, width, height, std::chrono::milliseconds(250));
            if (result != remoe::CaptureResult::Frame) {
                encoder->discard_input();
                continue;
            }
            auto frames = encoder->encode(true);
            if (frames.empty()) frames = encoder->drain();
            if (frames.empty() || frames.front().data.empty()) {
                throw std::runtime_error("AV1 encoder produced no test frame");
            }
            if (!encoder->reconfigure_bitrate(10'000'000)) {
                throw std::runtime_error("AV1 encoder rejected runtime bitrate reconfiguration");
            }
            std::cout << "AV1 encoder check passed: " << frames.front().data.size()
                      << " bytes, " << (frames.front().key_frame ? "key frame" : "frame")
                      << "; runtime bitrate update passed\n";
            return 0;
        }
        throw std::runtime_error(result == remoe::CaptureResult::NoFrame ?
            "desktop capture had no new frame during AV1 encoder check" :
            "desktop capture was unavailable during AV1 encoder check");
#endif
    }
    ensure_firewall_rule();
    std::optional<remoe::ManagedHostIdentity> host_identity;
    std::string signaling_invite;
    std::string direct_key;
    std::unique_ptr<remoe::DirectHostListener> direct_listener;
    if (options.direct) {
        direct_key = remoe::load_direct_key_file(options.direct_key_file);
        direct_listener = std::make_unique<remoe::DirectHostListener>(options.bind_address, options.port);
        std::cout << "Direct TLS-PSK listen: " << options.bind_address << ":" << options.port
                  << " (no DNS/SNI; configure TCP firewall/NAT explicitly)\n" << std::flush;
    } else if (options.legacy_invite) {
        signaling_invite = remoe::create_webrtc_signaling_invite(options.signaling_url);
    } else {
        std::optional<remoe::ManagedHostIdentity> saved_identity;
        try {
            saved_identity = remoe::load_host_identity();
        } catch (const std::exception& error) {
            if (!options.repair) throw;
            std::cerr << "Ignoring unusable saved Host identity: " << error.what() << '\n';
        }
        if (options.repair || !saved_identity) {
            std::cout << "\nWaiting for account pairing...\n" << std::flush;
            host_identity = remoe::pair_managed_webrtc_host(
                options.signaling_url, options.repair ? saved_identity : std::nullopt,
                [](std::string code) {
                    std::cout << "Pairing code: " << code
                              << "\nEnter this code on the remoe web page within 10 minutes.\n"
                              << std::flush;
                }, [] { return !g_running.load(); });
            remoe::save_host_identity(*host_identity);
            std::cout << "Host paired and credential protected with Windows DPAPI.\n";
        } else {
            host_identity = *saved_identity;
        }
    }
    std::cout << (options.physical_display ? "Physical display " : "Display output ")
              << options.physical_display.value_or(output) << ": " << capture->width() << 'x'
              << capture->height();
#if defined(REMOE_GDI_CAPTURE_HOST)
    std::wcout << L" (GDI " << capture->device_name() << L")";
#endif
    std::cout << "\nClient FPS limit: ";
    if (options.max_fps) std::cout << options.max_fps;
    else std::cout << "unlimited";
    std::cout << "\nClient bitrate limit: ";
    if (options.max_bitrate_mbps) std::cout << options.max_bitrate_mbps << " Mbps";
    else std::cout << "unlimited";
    std::cout << '\n';
    if (!options.direct) std::cout << "\nRegistering with signaling server...\n" << std::flush;

    std::unique_ptr<remoe::HostClipboardHistory> clipboard_history;
    if (options.clipboard_history) {
        if (remoe::is_running_as_local_system()) {
            std::cerr << "Clipboard history is unavailable for LocalSystem workers.\n";
        } else {
            clipboard_history = remoe::HostClipboardHistory::create();
            if (!clipboard_history) std::cerr << "Clipboard history requires a user LocalAppData folder.\n";
        }
    }
    const bool clipboard_history_available = clipboard_history != nullptr;

#if defined(REMOE_X264_HOST)
    const remoe::VideoCodecs host_codecs{remoe::VideoCodec::H264, {remoe::VideoCodec::H264}};
#else
    remoe::VideoCodecs host_codecs{remoe::VideoCodec::AV1, {}};
    // Test encoder initialization before offering a fallback.
    // Legacy clients still use the original AV1 path, even if a probe fails.
    for (const auto codec : {remoe::VideoCodec::AV1, remoe::VideoCodec::H265, remoe::VideoCodec::H264}) {
        try {
#if defined(REMOE_GDI_HARDWARE_HOST)
            auto probe = remoe::create_cpu_video_encoder(codec, 1280, 720, 30, 8'000'000);
#else
            auto probe = remoe::create_hardware_video_encoder(codec, capture->device(), 1280, 720, 30, 8'000'000);
#endif
            host_codecs.candidates->push_back(codec);
        } catch (const std::exception& error) {
            std::cerr << remoe::video_codec_name(codec) << " encoder unavailable for RTP negotiation: "
                      << error.what() << '\n';
        }
    }
#endif
#if !defined(REMOE_GDI_CAPTURE_HOST)
    remoe::display_session::TargetIds display_ids;
#endif
    const auto epoch = Clock::now();
    bool first_registration = true;
    bool invite_printed = false;
    while (g_running) {
        std::atomic_bool session_running{true};
        std::atomic_bool key_frame_requested{false};
        std::atomic_bool cursor_state_refresh_requested{false};
        std::atomic_bool clipboard_enabled{false};
        std::atomic_bool file_clipboard_enabled{false};
#if !defined(REMOE_GDI_CAPTURE_HOST)
        const bool confirm_files = remoe::confirms_files(options.file_clipboard_mode);
        std::atomic_bool confirmed_files_enabled{false};
        remoe::ConfirmedFileClipboard confirmed_files;
#endif
        std::atomic<std::uint32_t> clipboard_history_subscription{0};
        const remoe::FileClipboardLog file_clipboard_log = [](std::string_view line) {
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            std::fprintf(stderr, "[%lld] %.*s\n", static_cast<long long>(now_ms),
                         static_cast<int>(line.size()), line.data());
        };
        remoe::FileClipboardTransfer file_clipboard{file_clipboard_log}; // serialized by input_thread
        remoe::download::Host download;
        DWORD file_receive_sequence = 0;
        std::optional<DWORD> published_file_sequence;
        FileClipboardUpdateWindow file_updates;
        std::atomic_bool text_input_enabled{false};
        std::atomic_bool text_edits_enabled{false};
        remoe::TextEditChain text_edit_chain; // guarded by input_mutex
        HWND text_edit_focus = nullptr;
        unsigned long long text_edit_desktop = 0;
        std::atomic<DWORD> clipboard_sequence{GetClipboardSequenceNumber()};
        std::atomic_uint32_t outbound_clipboard_sequence{0};
        std::mutex input_mutex;
#if !defined(REMOE_GDI_CAPTURE_HOST)
        namespace displays = remoe::display_session;
        remoe::ManagedVirtualDisplay session_vdd(vdd_instance);
        remoe::ManagedVirtualDisplay fallback_vdd(vdd_instance);
        std::unique_ptr<remoe::DesktopCapture> selected_capture;
        std::optional<displays::Request> display_request; // input_mutex
        std::uint32_t display_generation = 0;            // input_mutex
        bool display_input_paused = false;               // input_mutex
        bool display_frame_armed = false;                 // input_mutex
        bool display_frame_sent = false;                 // input_mutex
        std::uint32_t display_resume_token = 0;          // input_mutex
        bool display_target_missing = false;              // input_mutex
        bool display_controls_ready = false;             // input_mutex
#endif
        std::unordered_set<std::uint32_t> pressed_keys;
        std::unordered_set<remoe::protocol::InputType> pressed_buttons;
        bool injection_warning_shown = false;
        // Owns all SendInput calls and pressed state. Also releases keys on
        // desktop changes, disconnects and early handshake/exception exits.
        remoe::InputDesktopThread input_thread([&] {
            file_updates.stop();
            release_remote_inputs(pressed_keys, pressed_buttons);
            injection_warning_shown = false;
        }, {}, remoe::InputDesktopThread::kInputAccess | DESKTOP_CREATEWINDOW, "input");
        std::atomic<remoe::WebRtcTransport*> active_transport{nullptr};
        std::mutex adaptive_controller_mutex;
        std::shared_ptr<remoe::AdaptiveStreamController> adaptive_controller;

        const auto current_adaptive_controller = [&] {
            std::lock_guard lock(adaptive_controller_mutex);
            return adaptive_controller;
        };

        struct SessionHandshake {
            std::mutex mutex;
            std::condition_variable changed;
            std::optional<remoe::protocol::ClientConfig> request;
            bool video_open = false;
            bool video_data_open = false;
            bool client_ready = false;
        } handshake;

        remoe::WebRtcTransport::Callbacks control_callbacks;
        control_callbacks.allow_system_audio_send = options.send_system_audio;
        control_callbacks.control_extensions.push_back(remoe::SessionExtension::TextEdits);
        control_callbacks.control_extensions.push_back(remoe::SessionExtension::WeakNetwork);
        // An Android peer must know which v12 file protocol this host understands
        // before it sets the existing FCLP flag. This does not opt a client in.
        if (options.file_clipboard_mode != remoe::HostFileClipboardMode::Disabled) {
            control_callbacks.control_extensions.push_back(remoe::SessionExtension::FileClipboard);
        }
        if (clipboard_history_available) {
            control_callbacks.control_extensions.push_back(remoe::SessionExtension::ClipboardHistory);
        }
#if !defined(REMOE_GDI_CAPTURE_HOST)
        control_callbacks.control_extensions.push_back(remoe::SessionExtension::AdaptiveResolution);
        if (!display_locked) {
            control_callbacks.control_extensions.push_back(remoe::SessionExtension::Displays);
        }
#endif
        control_callbacks.on_local_candidate = [](auto candidate) {
            if (candidate.candidate.find(" typ srflx ") != std::string::npos) {
                std::cout << "WebRTC STUN reflexive candidate gathered\n";
            }
        };
        control_callbacks.on_open = [] {
            std::cout << "WebRTC control DataChannel connected\n";
        };
        control_callbacks.on_video_open = [&] {
            {
                std::lock_guard lock(handshake.mutex);
                handshake.video_open = true;
            }
            handshake.changed.notify_all();
            std::cout << "WebRTC standard video track connected\n";
        };
        control_callbacks.on_video_data_open = [&] {
            {
                std::lock_guard lock(handshake.mutex);
                handshake.video_data_open = true;
            }
            handshake.changed.notify_all();
            std::cout << "WebRTC low-latency video DataChannel connected\n";
        };
        control_callbacks.on_video_keyframe_requested = [&] {
            key_frame_requested = true;
        };
        control_callbacks.on_video_feedback = [&](auto feedback) {
            if (auto controller = current_adaptive_controller()) {
                remoe::AdaptiveStreamController::NetworkFeedback observation;
                observation.receiver_report = feedback.receiver_report;
                observation.delivered_bps = feedback.delivered_bps;
                observation.delay_overuse = feedback.delay_overuse;
                observation.loss_fraction = feedback.loss_fraction;
                observation.nack_packets = feedback.nack_packets;
                controller->observe_network(observation);
            }
        };
        control_callbacks.on_video_pacing_overflow = [&] {
            key_frame_requested = true;
        };
        control_callbacks.on_binary = [&](std::vector<std::uint8_t> message) {
#if !defined(REMOE_GDI_CAPTURE_HOST)
            if (options.file_clipboard_mode != remoe::HostFileClipboardMode::Automatic &&
                message.size() >= sizeof(std::uint32_t)) {
                std::uint32_t magic;
                std::memcpy(&magic, message.data(), sizeof(magic));
                if (magic == remoe::kFileClipboardMagic) {
                    if (confirmed_files_enabled && session_running && g_running)
                        confirmed_files.enqueue(std::move(message));
                    return;
                }
            }
#endif
            const auto host_receive_us = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - epoch).count());
            std::lock_guard lock(input_mutex);
            if (!session_running) return;
            if (message.size() == sizeof(remoe::protocol::ClockSyncRequest)) {
                remoe::protocol::ClockSyncRequest request;
                std::memcpy(&request, message.data(), sizeof(request));
                auto* transport = active_transport.load();
                if (request.magic == remoe::protocol::kClockSyncMagic &&
                    request.version == remoe::protocol::kVersion &&
                    request.header_size == sizeof(request) && request.reserved == 0 &&
                    transport) {
                    remoe::protocol::ClockSyncResponse response;
                    response.sequence = request.sequence;
                    response.client_send_us = request.client_send_us;
                    response.host_receive_us = host_receive_us;
                    response.host_send_us = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            Clock::now() - epoch).count());
                    if (!transport->send_binary(std::span<const std::uint8_t>(
                            reinterpret_cast<const std::uint8_t*>(&response), sizeof(response)))) {
                        session_running = false;
                        handshake.changed.notify_all();
                    }
                    return;
                }
            }
            if (message.size() >= sizeof(std::uint32_t)) {
                std::uint32_t magic;
                std::memcpy(&magic, message.data(), sizeof(magic));
                if (magic == remoe::kTextEditMagic) {
                    if (!text_edits_enabled.load()) return;
                    auto edit = remoe::text_edit_events(message);
                    if (!edit) {
                        std::cerr << "Invalid text edit message over WebRTC\n";
                        session_running = false;
                        handshake.changed.notify_all();
                        return;
                    }
                    if (!text_edit_chain.begin(*edit)) return;
                    bool applied = false;
                    input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                        if (!session_running || !desktop.available) return;
                        GUITHREADINFO gui{};
                        gui.cbSize = sizeof(gui);
                        const HWND focus = GetGUIThreadInfo(0, &gui) ? gui.hwndFocus : nullptr;
                        if (edit->base != 0 && (desktop.generation != text_edit_desktop ||
                            focus != text_edit_focus || (edit->destructive && !focus))) return;
                        if (edit->destructive && (GetAsyncKeyState(VK_CONTROL) < 0 ||
                            GetAsyncKeyState(VK_MENU) < 0 || GetAsyncKeyState(VK_SHIFT) < 0 ||
                            GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0)) return;
                        SetLastError(ERROR_SUCCESS);
                        const UINT requested = static_cast<UINT>(edit->inputs.size());
                        const UINT sent = SendInput(requested, edit->inputs.data(), sizeof(INPUT));
                        const DWORD error = GetLastError();
                        report_input_result("text edit", sent, requested, error, injection_warning_shown);
                        applied = sent == requested;
                        text_edit_focus = focus;
                        text_edit_desktop = desktop.generation;
                    });
                    text_edit_chain.finish(*edit, applied);
                    return;
                }
                if (magic == remoe::kClipboardHistoryRequestMagic) {
                    auto* transport = active_transport.load();
                    if (!clipboard_history_available || !transport ||
                        !transport->supports_extension(remoe::SessionExtension::ClipboardHistory)) return;
                    if (auto request = remoe::decode_clipboard_history_request(message)) {
                        if (request->subscribe) {
                            clipboard_history_subscription = request->id;
                        } else {
                            auto id = request->id;
                            clipboard_history_subscription.compare_exchange_strong(id, 0);
                        }
                    }
                    return;
                }
                if (remoe::display_session::matches(message)) {
#if !defined(REMOE_GDI_CAPTURE_HOST)
                    const auto* transport = active_transport.load();
                    const auto command = displays::decode_request(message);
                    if (!display_controls_ready || !transport || !command ||
                        !transport->supports_extension(remoe::SessionExtension::Displays)) return;
                    if (command->op == displays::Op::Arm) {
                        if (command->a == display_generation && display_generation) display_frame_armed = true;
                    } else if (command->op == displays::Op::Resume) {
                        if (command->a == display_generation && display_frame_armed) display_resume_token = command->token;
                    } else if (!display_request) {
                        display_request = command;
                        if (!display_locked && command->op != displays::Op::List) display_input_paused = true;
                    }
#endif
                    return;
                }
                if (magic == remoe::protocol::kTextInputMagic) {
                    text_edit_chain.invalidate();
                    auto inputs = remoe::text_input_events(message);
                    if (!text_input_enabled.load() || !inputs) {
                        std::cerr << "Invalid text input message over WebRTC\n";
                        session_running = false;
                        handshake.changed.notify_all();
                        return;
                    }
                    input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                        if (!desktop.available) return; // drop, never replay PIN text
                        if (!inputs->empty()) {
                            SetLastError(ERROR_SUCCESS);
                            const UINT requested = static_cast<UINT>(inputs->size());
                            const UINT sent = SendInput(requested, inputs->data(), sizeof(INPUT));
                            const DWORD error = GetLastError();
                            report_input_result("text", sent, requested, error, injection_warning_shown);
                        }
                    });
                    return;
                }
            }
            if (message.size() >= sizeof(remoe::FileClipboardHeader)) {
                remoe::FileClipboardHeader h;
                std::memcpy(&h, message.data(), sizeof(h));
                if (h.magic == remoe::kFileClipboardMagic) {
                    if (!file_clipboard_enabled) return;
                    if (h.kind >= remoe::download::Request) {
                        download.control(h, message.size());
                        return;
                    }
                    input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                        if (!desktop.available || !desktop.default_desktop) { file_clipboard.cancel_receive(); return; }
                        if (h.kind == 1) file_receive_sequence = GetClipboardSequenceNumber();
                        bool accepted = false;
                        if (auto path = file_clipboard.receive(message)) {
                            if (file_receive_sequence != GetClipboardSequenceNumber()) {
                                remoe::log_file_clipboard(file_clipboard_log, "publish_skipped_sequence_changed", h);
                            } else {
                                file_updates.start(file_clipboard_log);
                                accepted = remoe::write_clipboard_file(*path, file_clipboard_log, h,
                                                                       file_updates.window());
                            }
                            if (accepted) {
                                const DWORD published = GetClipboardSequenceNumber();
                                clipboard_sequence = published;
                                published_file_sequence = published;
                            }
                        }
                        if (h.kind == 3) {
                            h.kind = accepted ? 5 : 6; h.payload_size = 0;
                            if (auto* transport = active_transport.load())
                                (void)transport->send_binary(remoe::make_file_clipboard_message(h));
                        }
                    });
                    return;
                }
            }
            if (message.size() >= sizeof(remoe::protocol::ClipboardHeader)) {
                remoe::protocol::ClipboardHeader header;
                std::memcpy(&header, message.data(), sizeof(header));
                if (header.magic == remoe::protocol::kClipboardMagic) {
                    const bool valid = header.version == remoe::protocol::kVersion &&
                        header.header_size == sizeof(header) &&
                        header.payload_size <= remoe::protocol::kMaxClipboardTextSize &&
                        message.size() == sizeof(header) + header.payload_size &&
                        clipboard_enabled.load();
                    if (!valid) {
                        std::cerr << "Invalid clipboard message over WebRTC\n";
                        session_running = false;
                        handshake.changed.notify_all();
                        return;
                    }
                    const std::string_view text(
                        reinterpret_cast<const char*>(message.data() + sizeof(header)),
                        header.payload_size);
                    input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                        // Do not bridge the user's clipboard into the login desktop.
                        if (!desktop.available || !desktop.default_desktop) return;
                        file_clipboard.cancel_receive();
                        if (remoe::write_clipboard_text(text)) {
                            clipboard_sequence = GetClipboardSequenceNumber();
                        } else {
                            std::cerr << "Could not update the Windows clipboard\n";
                        }
                    });
                    return;
                }
            }
            if (message.size() == sizeof(remoe::protocol::ClientConfig)) {
                remoe::protocol::ClientConfig request;
                std::memcpy(&request, message.data(), sizeof(request));
                if (request.magic == remoe::protocol::kClientConfigMagic) {
                    {
                        std::lock_guard handshake_lock(handshake.mutex);
                        if (handshake.request) {
                            session_running = false;
                        } else {
                            handshake.request = request;
                        }
                    }
                    handshake.changed.notify_all();
                    return;
                }
            }
            if (message.size() == sizeof(remoe::protocol::StreamReady)) {
                remoe::protocol::StreamReady ready;
                std::memcpy(&ready, message.data(), sizeof(ready));
                if (ready.magic == remoe::protocol::kStreamReadyMagic &&
                    ready.version == remoe::protocol::kVersion &&
                    ready.header_size == sizeof(ready)) {
                    {
                        std::lock_guard handshake_lock(handshake.mutex);
                        handshake.client_ready = true;
                    }
                    handshake.changed.notify_all();
                    return;
                }
            }
            if (message.size() != sizeof(remoe::protocol::InputEvent)) {
                std::cerr << "Invalid WebRTC control message size\n";
                session_running = false;
                handshake.changed.notify_all();
                return;
            }

            remoe::protocol::InputEvent event;
            std::memcpy(&event, message.data(), sizeof(event));
            const bool valid_header = event.magic == remoe::protocol::kInputMagic &&
                event.version == remoe::protocol::kVersion &&
                event.header_size == sizeof(event);
            if (valid_header &&
                event.type == remoe::protocol::InputType::RequestKeyFrame) {
                if (event.flags != 0 || event.value1 != 0 || event.value2 != 0) {
                    std::cerr << "Invalid key-frame request over WebRTC\n";
                    session_running = false;
                    handshake.changed.notify_all();
                } else {
                    key_frame_requested = true;
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::RequestCursorState) {
                if (event.flags != 0 || event.value1 != 0 || event.value2 != 0) {
                    std::cerr << "Invalid cursor-state request over WebRTC\n";
                    session_running = false;
                    handshake.changed.notify_all();
                } else {
                    cursor_state_refresh_requested = true;
                }
                return;
            }
            if (event.type != remoe::protocol::InputType::MouseMove &&
                event.type != remoe::protocol::InputType::MouseMoveRelative) text_edit_chain.invalidate();
#if !defined(REMOE_GDI_CAPTURE_HOST)
            if (valid_header && (display_input_paused || display_target_missing) &&
                event.type != remoe::protocol::InputType::Keyboard) return;
#endif
            bool valid_input = valid_header;
            if (valid_header) input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                if (!desktop.available) return;
                valid_input = inject_input_event(event, capture->left(), capture->top(), capture->width(),
                                                capture->height(), pressed_keys, pressed_buttons,
                                                injection_warning_shown);
            });
            if (!valid_input) {
                std::cerr << "Invalid remote input event over WebRTC\n";
                session_running = false;
                handshake.changed.notify_all();
            }
        };
        control_callbacks.on_closed = [&] {
            if (session_running.exchange(false)) std::fprintf(stderr, "Control DataChannel closed by transport.\n");
#if !defined(REMOE_GDI_CAPTURE_HOST)
            confirmed_files.disconnect();
#endif
            handshake.changed.notify_all();
        };
        control_callbacks.on_error = [&](std::string error) {
            std::cerr << "WebRTC control error: " << error << '\n';
            session_running = false;
#if !defined(REMOE_GDI_CAPTURE_HOST)
            confirmed_files.disconnect();
#endif
            handshake.changed.notify_all();
        };

        std::unique_ptr<remoe::WebRtcTransport> control_channel;
        try {
            auto on_registered = [&] {
                if (options.legacy_invite) {
                    if (!invite_printed) {
                        std::cout << "WebRTC invite URL: " << signaling_invite << '\n';
                        invite_printed = true;
                    } else {
                        std::cout << "Signaling reconnected\n";
                    }
                } else if (first_registration) {
                    std::cout << "Host is online in the account device list\n";
                    first_registration = false;
                } else {
                    std::cout << "Signaling reconnected\n";
                }
                std::cout << "Waiting for client (Ctrl+C to stop)\n" << std::flush;
            };
            if (options.direct) {
                std::cout << "Waiting for authenticated direct client...\n" << std::flush;
                control_channel = direct_listener->accept(direct_key, std::move(control_callbacks),
                    [] { return !g_running.load(); }, host_codecs);
            } else if (options.legacy_invite) {
                control_channel = remoe::establish_webrtc_over_websocket(
                    remoe::WebRtcTransport::Role::Answerer, signaling_invite,
                    std::move(control_callbacks), (std::chrono::milliseconds::max)(),
                    [] { return !g_running.load(); }, std::move(on_registered), host_codecs);
            } else {
                control_channel = remoe::establish_managed_host_webrtc(
                    options.signaling_url, *host_identity, std::move(control_callbacks),
                    (std::chrono::milliseconds::max)(),
                    [] { return !g_running.load(); }, std::move(on_registered), host_codecs);
            }
            active_transport = control_channel.get();
        } catch (const std::exception& error) {
            session_running = false;
            if (!g_running) break;
            std::cerr << "Client WebRTC setup failed: " << error.what()
                      << "\nHost remains available\n";
            continue;
        }

        remoe::protocol::ClientConfig request;
        {
            std::unique_lock lock(handshake.mutex);
            while (g_running && session_running &&
                   !(handshake.request.has_value() && handshake.video_open)) {
                handshake.changed.wait_for(lock, std::chrono::milliseconds(250));
            }
            if (!g_running || !session_running) {
                control_channel->close();
                continue;
            }
            request = *handshake.request;
        }

        StreamSettings settings;
        if (!validate_client_settings(request, options, settings)) {
            std::cerr << "Client rejected: invalid protocol v12 stream request\n";
            control_channel->close();
            continue;
        }
        const bool low_latency_video =
            (request.flags & remoe::protocol::kClientLowLatencyVideo) != 0;
        const auto video_codec = control_channel->negotiated_video_codec();
        if ((low_latency_video && video_codec != host_codecs.legacy) ||
            (settings.rate_control == remoe::protocol::VideoRateControl::FixedQuality &&
             video_codec != remoe::VideoCodec::AV1)) {
            std::cerr << "Requested video mode is not supported with " << remoe::video_codec_name(video_codec) << '\n';
            control_channel->close();
            continue;
        }
        if (low_latency_video) {
            std::unique_lock lock(handshake.mutex);
            while (g_running && session_running && !handshake.video_data_open) {
                handshake.changed.wait_for(lock, std::chrono::milliseconds(250));
            }
            if (!g_running || !session_running) {
                control_channel->close();
                continue;
            }
        }
        clipboard_enabled = (request.flags & remoe::protocol::kClientClipboardText) != 0;
        const bool peer_files = (request.flags & remoe::protocol::kClientClipboardFile) != 0;
        file_clipboard_enabled = peer_files && options.file_clipboard_mode == remoe::HostFileClipboardMode::Automatic;
#if !defined(REMOE_GDI_CAPTURE_HOST)
        confirmed_files_enabled = peer_files && confirm_files;
#endif
        remoe::log_file_clipboard(file_clipboard_log, !peer_files ||
            options.file_clipboard_mode == remoe::HostFileClipboardMode::Disabled ? "session_disabled" :
            file_clipboard_enabled ? "session_enabled" : "session_confirm_each");
        text_input_enabled = (request.flags & remoe::protocol::kClientTextInput) != 0;
        text_edits_enabled = control_channel->supports_extension(remoe::SessionExtension::TextEdits);
        const bool stream_status_v12 = control_channel->has_stream_status_v12();
        const bool stream_status_enabled = stream_status_v12 ||
            (request.flags & remoe::protocol::kClientStreamStatus) != 0;
        const bool cursor_state_enabled =
            (request.flags & remoe::protocol::kClientCursorState) != 0;
#if defined(REMOE_GDI_CAPTURE_HOST)
        // Cursor-aware clients draw the pointer from Host feedback. Keep GDI
        // compositing only for older/native clients that do not request it.
        capture->set_cursor_compositing_enabled(!cursor_state_enabled);
#endif
        {
            std::lock_guard lock(adaptive_controller_mutex);
            adaptive_controller.reset();
        }

        std::uint32_t working_bitrate_bps = settings.bitrate_bps;
        std::uint64_t pacing_bitrate_bps = low_latency_video ? 0 :
            static_cast<std::uint64_t>(settings.bitrate_bps) * 2u;
        std::chrono::milliseconds pacing_interval{2};
        if (!low_latency_video &&
            settings.rate_control == remoe::protocol::VideoRateControl::Cbr) {
            using Policy = remoe::AdaptiveStreamController::Policy;
            const auto policy = control_channel->supports_extension(remoe::SessionExtension::WeakNetwork)
                ? Policy::WeakNetwork : Policy::Standard;
            auto controller = std::make_shared<remoe::AdaptiveStreamController>(
                settings.bitrate_bps, settings.fps, policy);
            const auto initial = controller->initial_decision();
            working_bitrate_bps = initial.media_bitrate_bps;
            pacing_bitrate_bps = initial.pacing_bitrate_bps;
            pacing_interval = initial.pacing_interval;
            {
                std::lock_guard lock(adaptive_controller_mutex);
                adaptive_controller = std::move(controller);
            }
        }
        if (!low_latency_video &&
            (!control_channel->configure_video_pacing(pacing_bitrate_bps) ||
             !control_channel->update_video_pacing(pacing_bitrate_bps, pacing_interval))) {
            std::cerr << "Could not configure the WebRTC RTP video pacer\n";
            control_channel->close();
            continue;
        }
        if (low_latency_video) {
            std::cout << "WebCodecs low-latency channel: immediate frame delivery; media "
                      << working_bitrate_bps / 1'000'000.0 << " Mbps\n";
        } else {
            std::cout << "Adaptive RTP pacing: " << pacing_bitrate_bps / 1'000'000.0
                      << " Mbps, " << pacing_interval.count() << " ms; media starts at "
                      << working_bitrate_bps / 1'000'000.0 << " Mbps, client ceiling "
                      << settings.bitrate_bps / 1'000'000.0 << " Mbps\n";
        }

#if defined(REMOE_GDI_HARDWARE_HOST)
        // The GDI upload path encodes at capture size without scaling.
        const auto encode_scale_percent = 100u;
#else
        const auto encode_scale_percent = settings.scale_percent;
#endif
        auto encoded_width = scaled_dimension(capture->width(), encode_scale_percent);
        auto encoded_height = scaled_dimension(capture->height(), encode_scale_percent);
#if !defined(REMOE_GDI_CAPTURE_HOST)
        remoe::ResolutionLadder resolution({encoded_width, encoded_height}, settings.bitrate_bps);
        auto resolution_budget = settings.bitrate_bps;
        const bool adaptive_rtp_size = !low_latency_video && video_codec == remoe::VideoCodec::AV1 &&
            settings.rate_control == remoe::protocol::VideoRateControl::Cbr &&
            control_channel->supports_extension(remoe::SessionExtension::AdaptiveResolution);
#endif

        const auto create_session_encoder = [&](std::uint32_t width, std::uint32_t height) {
#if defined(REMOE_X264_HOST)
            return remoe::create_x264_h264_encoder(width, height, settings.fps, working_bitrate_bps);
#elif defined(REMOE_GDI_HARDWARE_HOST)
            return remoe::create_cpu_video_encoder(video_codec, width, height, settings.fps,
                working_bitrate_bps, settings.rate_control, settings.quality);
#else
            return remoe::create_hardware_video_encoder(video_codec, capture->device(), width, height,
                settings.fps, working_bitrate_bps, settings.rate_control, settings.quality);
#endif
        };
        decltype(create_session_encoder(encoded_width, encoded_height)) encoder;
        try {
            encoder = create_session_encoder(encoded_width, encoded_height);
#if !defined(REMOE_GDI_CAPTURE_HOST)
            capture->use_device(encoder->device());
#endif
        } catch (const std::exception& error) {
            std::cerr << "Could not initialize the negotiated " << remoe::video_codec_name(video_codec)
                      << " stream: " << error.what() << '\n';
            control_channel->close();
            continue; // Do not change the codec of an established RTP track.
        }
        std::cout << "Video encoder: " << encoder->name() << '\n';
        std::cout << "Client requested: " << settings.fps << " fps, ";
        if (settings.rate_control == remoe::protocol::VideoRateControl::FixedQuality) {
            std::cout << "fixed quality " << settings.quality;
        } else {
            std::cout << settings.bitrate_bps / 1'000'000.0 << " Mbps CBR";
        }
#if defined(REMOE_GDI_HARDWARE_HOST)
        std::cout << ", capture resolution ("
#else
        std::cout << ", " << settings.scale_percent << "% resolution ("
#endif
                  << encoded_width << 'x' << encoded_height << ")\n";

        remoe::protocol::StreamHeader stream_header;
        stream_header.codec = remoe::video_codec_wire_value(video_codec);
        stream_header.codec_profile = encoder->profile_level_id();
        stream_header.width = encoded_width;
        stream_header.height = encoded_height;
        stream_header.fps_num = settings.fps;
        stream_header.bitrate_bps = settings.bitrate_bps;
        stream_header.rate_control = settings.rate_control;
        stream_header.quality = settings.quality;
        if (!control_channel->send_binary(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(&stream_header), sizeof(stream_header)))) {
            continue;
        }
        if (stream_status_enabled &&
            !control_channel->send_stream_status(
                settings.rate_control == remoe::protocol::VideoRateControl::Cbr
                    ? working_bitrate_bps : 0,
                pacing_bitrate_bps)) {
            continue;
        }

        {
            std::unique_lock lock(handshake.mutex);
            while (g_running && session_running && !handshake.client_ready) {
                handshake.changed.wait_for(lock, std::chrono::milliseconds(250));
            }
        }
        if (!g_running || !session_running) {
            control_channel->close();
            continue;
        }

        // Start only for a negotiated track, after the client-ready handshake.
        std::jthread audio_worker;
        const auto audio_bitrate = control_channel->audio_bitrate_bps();
        if (options.send_system_audio && audio_bitrate != 0) {
            try {
                audio_worker = std::jthread([&, audio_bitrate](std::stop_token stop) {
                    const auto session_active = [&] {
                        return session_running && g_running && control_channel->is_open();
                    };
                    const auto audio_active = [&] {
                        return session_active() && control_channel->is_audio_open();
                    };
                    while (!stop.stop_requested() && session_active() && !audio_active())
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    if (stop.stop_requested() || !audio_active()) return;
                    std::cout << "Negotiated Opus audio: " << audio_bitrate / 1000 << " kbps\n";
                    remoe::capture_system_audio(stop, [&](auto packet, std::uint64_t timestamp) {
                        return audio_active() && control_channel->send_audio_frame(packet, timestamp);
                    }, [](const char* error) { std::cerr << "Audio capture: " << error << '\n'; },
                        audio_bitrate, audio_active);
                });
            } catch (const std::exception& error) {
                std::cerr << "Could not start audio capture: " << error.what() << '\n';
            }
        }

#if !defined(REMOE_GDI_CAPTURE_HOST)
        // Start only after validated ClientConfig and ClientReady. Join before
        // destroying the per-session transport, including on exceptions.
        std::jthread confirmed_file_worker;
        if (confirmed_files_enabled) {
            const auto connected = [&] { return session_running && g_running && control_channel->is_open(); };
            confirmed_file_worker = std::jthread([&, connected](std::stop_token stop) {
                confirmed_files.run(stop, options.file_clipboard_mode, {
                    connected,
                    [&](auto bytes) { return connected() && control_channel->send_binary(bytes); },
                    [&] { return control_channel->buffered_amount(); },
                    [&](const auto& path, auto header, DWORD sequence) {
                        bool accepted = false;
                        input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                            if (!connected() || !desktop.available || !desktop.default_desktop ||
                                sequence != GetClipboardSequenceNumber()) return;
                            file_updates.start(file_clipboard_log);
                            accepted = remoe::write_clipboard_file(path, file_clipboard_log, header, file_updates.window());
                            if (accepted) {
                                const DWORD published = GetClipboardSequenceNumber();
                                clipboard_sequence = published;
                                published_file_sequence = published;
                            }
                        });
                        return accepted;
                    }
                }, file_clipboard_log);
            });
        }
#endif

        // The remote picker must leave input and clipboard processing responsive.
        std::jthread download_worker([&](std::stop_token stop) {
            DWORD session = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &session);
            const auto connected = [&] {
                return !stop.stop_requested() && g_running && session_running && control_channel->is_open();
            };
            const auto pick = [&](remoe::download::Source& source, const auto& active) {
                auto file = remoe::user_file_clipboard::capture(session, 0, file_clipboard_log, active,
                                                                remoe::is_running_as_local_system());
                if (file && active()) remoe::user_file_clipboard::offer_as_user(source, *file, file_clipboard_log);
            };
            while (file_clipboard_enabled && connected()) {
                download.serve(pick, [&](auto bytes) { return connected() && control_channel->send_binary(bytes); },
                    [&] { return control_channel->buffered_amount(); },
                    [&] { return connected() && remoe::user_file_clipboard::on_default_desktop(); });
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });
        bool first_input = true;
        // File transport must not wait for a video frame, capture timeout, or
        // encoder recovery. Clipboard access still runs on the serialized input
        // desktop thread, preserving desktop guards and sequence suppression.
        std::jthread clipboard_monitor([&](std::stop_token stop) {
            remoe::ClipboardHistoryTransfer history_transfer;
            bool first_clipboard_poll = true;
            bool desktop_skipped = false;
            auto last_probe = std::chrono::steady_clock::time_point::min();
            std::optional<bool> last_file_format;
            HWND last_file_owner = nullptr;
            const UINT virtual_file_format = RegisterClipboardFormatW(L"FileGroupDescriptorW");
            DWORD worker_session = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &worker_session);
            const bool service_clipboard = remoe::is_running_as_local_system();
            std::optional<DWORD> last_user_probe;
            if (file_clipboard_enabled) remoe::log_file_clipboard(file_clipboard_log, "monitor_started");
            try {
                while (!stop.stop_requested() && g_running && session_running && control_channel->is_open()) {
                    bool sending = false;
                    bool history_desktop_available = false;
                    const auto history_id = clipboard_history_subscription.load();
                    history_transfer.set_subscription(history_id);
                    std::optional<std::pair<DWORD, unsigned long long>> user_probe;
                    if (clipboard_enabled || file_clipboard_enabled || history_id != 0) {
                        input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                            if (!desktop.available || !desktop.default_desktop) {
                                if (file_clipboard_enabled && !desktop_skipped) {
                                    remoe::log_file_clipboard(file_clipboard_log, desktop.available ?
                                        "scan_nondefault_desktop" : "scan_desktop_unavailable");
                                }
                                desktop_skipped = true;
                                file_clipboard.cancel_send(); file_clipboard.cancel_receive(); return;
                            }
                            history_desktop_available = true;
                            // Observe and update the sequence on the same serialized thread
                            // as receive/publication, so a remote file cannot echo back.
                            const DWORD current = GetClipboardSequenceNumber();
                            const DWORD previous = clipboard_sequence.exchange(current);
                            const bool changed = first_clipboard_poll || current != previous;
                            bool has_files = false;
                            bool send_file = false;
                            if (file_clipboard_enabled) {
                                const auto now = std::chrono::steady_clock::now();
                                file_updates.start(file_clipboard_log);
                                // Delayed Explorer rendering can leave the clipboard sequence
                                // unchanged until CF_HDROP is read. Do not wait for that sequence.
                                const bool notified = file_updates.take_update();
                                if (changed || notified || desktop_skipped || now >= last_probe + std::chrono::milliseconds(250)) {
                                    last_probe = now;
                                    has_files = remoe::clipboard_has_files();
                                    const HWND owner = GetClipboardOwner();
                                    const bool format_changed = last_file_format != has_files;
                                    const bool owner_changed = last_file_format.has_value() && owner && owner != last_file_owner;
                                    const bool from_peer = owner ? owner == file_updates.window() : published_file_sequence == current;
                                    if (changed || notified || desktop_skipped || format_changed || owner_changed) {
                                        DWORD owner_pid = 0, owner_session = 0;
                                        if (owner) GetWindowThreadProcessId(owner, &owner_pid);
                                        const bool owner_session_known = owner_pid && ProcessIdToSessionId(owner_pid, &owner_session);
                                        const bool has_text = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
                                        if (!from_peer && (changed || notified || format_changed || owner_changed)) {
                                            if (!service_clipboard) {
                                                send_file = has_files;
                                            } else if (owner_session_known && owner_session == worker_session &&
                                                       owner_pid != GetCurrentProcessId() && (has_files || !has_text) &&
                                                       last_user_probe != current) {
                                                last_user_probe = current;
                                                user_probe.emplace(current, desktop.generation);
                                            }
                                        }
                                        char line[256];
                                        const int n = std::snprintf(line, sizeof(line),
                                            "File clipboard: scan_default reason=%s seq=%lu previous=%lu hdrop=%d text=%d virtual=%d owner=%d owner_session_known=%d owner_session=%lu worker_session=%lu",
                                            first_clipboard_poll ? "initial" : desktop_skipped ? "desktop_resume" :
                                                changed ? "sequence" : notified ? "notification" : owner_changed ? "owner" : "format_only",
                                            current, previous, static_cast<int>(has_files),
                                            static_cast<int>(has_text),
                                            static_cast<int>(virtual_file_format && IsClipboardFormatAvailable(virtual_file_format)),
                                            static_cast<int>(owner != nullptr), static_cast<int>(owner_session_known),
                                            owner_session, worker_session);
                                        if (n > 0 && static_cast<std::size_t>(n) < sizeof(line))
                                            file_clipboard_log({line, static_cast<std::size_t>(n)});
                                    }
                                    last_file_format = has_files;
                                    last_file_owner = owner;
                                }
                            }
                            desktop_skipped = false;
                            if (changed) first_clipboard_poll = false;
                            if (changed || send_file) file_clipboard.cancel_send();
                            if (send_file) {
                                DWORD captured = current;
                                const auto source = remoe::read_clipboard_file(file_clipboard_log, &captured);
                                clipboard_sequence = captured;
                                if (source) file_clipboard.offer(*source);
                            } else if (changed && !has_files && clipboard_enabled) {
                                if (auto text = remoe::read_clipboard_text(); text &&
                                    !send_clipboard_text(*control_channel, *text, outbound_clipboard_sequence++)) session_running = false;
                            }
                            if (file_clipboard_enabled &&
                                !file_clipboard.pump_batch([&](auto bytes) { return control_channel->send_binary(bytes); },
                                                          [&] { return control_channel->buffered_amount(); })) session_running = false;
                            sending = file_clipboard.sending();
                        });
                    }
                    if (user_probe && !stop.stop_requested() && session_running && g_running) {
                        // Process startup and Explorer's delayed render never block input handling.
                        if (auto file = remoe::user_file_clipboard::capture(worker_session, user_probe->first,
                                                                          file_clipboard_log)) {
                            input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                                if (!desktop.available || !desktop.default_desktop ||
                                    desktop.generation != user_probe->second || !session_running ||
                                    GetClipboardSequenceNumber() != file->sequence) return;
                                clipboard_sequence = file->sequence;
                                last_user_probe = file->sequence;
                                file_clipboard.cancel_send();
                                remoe::user_file_clipboard::offer_as_user(file_clipboard, *file, file_clipboard_log);
                            });
                        }
                    }
                    if (history_id != 0 && clipboard_history) {
                        if (!history_desktop_available) {
                            history_transfer.pause();
                        } else if (!sending) {
                            history_transfer.pump_batch(
                                [&](auto& revision) { return clipboard_history->snapshot_if_changed(revision); },
                                [&](auto bytes) { return control_channel->send_binary(bytes); },
                                [&] { return control_channel->buffered_amount(); },
                                [&](auto id) { return session_running && g_running && !stop.stop_requested() &&
                                    clipboard_history_subscription.load() == id; });
                        }
                    }
                    std::this_thread::sleep_for(sending ? remoe::kClipboardFileActivePoll : remoe::kClipboardFileIdlePoll);
                }
            } catch (const std::exception& error) {
                std::cerr << "Clipboard worker failed: " << error.what() << '\n';
                session_running = false;
            }
            if (file_clipboard_enabled) remoe::log_file_clipboard(file_clipboard_log, "monitor_stopped");
        });
        std::optional<remoe::protocol::CursorState> last_cursor_state;
        std::uint32_t outbound_cursor_sequence = 0;
        std::uint64_t frame_number = 0;
        const std::size_t low_latency_buffer_limit = (std::clamp)(
            static_cast<std::size_t>(settings.bitrate_bps / 8u / 40u),
            std::size_t{64 * 1024}, std::size_t{512 * 1024});
        bool can_reconfigure = true;
        auto frame_interval =
            std::chrono::microseconds(1'000'000 / settings.fps);
        auto next_frame = Clock::now();
        auto next_adaptive_update = Clock::now() + std::chrono::milliseconds(250);
        auto next_encode_report = next_frame + std::chrono::seconds(1);
        std::uint64_t encode_elapsed_us = 0;
        std::uint32_t encode_samples = 0;
        std::uint32_t reported_encode_time_us = 0;
        remoe::MediaRecovery media_recovery;
        bool media_rebuild_pending = false;
#if defined(REMOE_GDI_CAPTURE_HOST)
        bool capture_unavailable = false;
#else
        remoe::DdCaptureRecovery capture_recovery;
        remoe::EncoderRecovery encoder_recovery;
        auto recovery_backend = encoder->backend();
        const auto encoder_failed = [&](const char* stage, const std::exception& error) {
            if (encoder) {
                recovery_backend = encoder_recovery.next_backend(encoder->backend());
                encoder->discard_input();
                // Discard this session instead of draining its stale access units.
                encoder.reset();
            }
            const bool retry = encoder_recovery.failed(Clock::now());
            std::fprintf(stderr, "Encoder %s failed (%u/%u): %s; %s\n", stage,
                         encoder_recovery.failures(), remoe::EncoderRecovery::kMaxFailures, error.what(),
                         retry ? "rebuilding encoder in existing session" : "retry budget exhausted; closing client session only");
            if (!retry) session_running = false;
        };
        const auto run_encoder = [&](const char* stage, auto operation) {
            try {
                operation();
                return true;
            } catch (const remoe::EncoderSessionFailure& error) {
                encoder_failed(stage, error);
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Encoder %s rejected: %s; closing client session only\n", stage, error.what());
                encoder->discard_input();
                encoder.reset();
                session_running = false;
            }
            return false;
        };
        const auto create_replacement_encoder = [&](remoe::HardwareEncoderBackend backend, ID3D11Device* device,
                                                    std::uint32_t width, std::uint32_t height) {
            auto candidate = remoe::create_hardware_video_encoder_for_backend(backend, video_codec, device,
                width, height, settings.fps, working_bitrate_bps, settings.rate_control, settings.quality);
            remoe::require_encoder_profile(candidate->profile_level_id(), stream_header.codec_profile);
            return candidate;
        };
        const auto report_encoder_fallback = [](const std::exception& error) {
            std::fprintf(stderr, "Encoder replacement unavailable: %s; trying the other backend for the same codec\n",
                         error.what());
        };
        const auto note_encoder_send = [&](const remoe::EncodedVideoFrame& packet, VideoSendResult result) {
            if (encoder_recovery.sent(packet.key_frame, !packet.data.empty(), result == VideoSendResult::Sent)) {
                std::fprintf(stderr, "Encoder recovered: sent replacement key frame in existing session.\n");
            }
        };
#endif
        const auto media_failed = [&](const char* stage, const std::exception& error) {
#if !defined(REMOE_GDI_CAPTURE_HOST)
            if (encoder) encoder->discard_input();
#endif
            media_rebuild_pending = true;
            const bool retry = media_recovery.failed(Clock::now());
            std::fprintf(stderr, "Media %s failure (%u/%u): %s; %s\n", stage,
                         media_recovery.failures(), remoe::MediaRecovery::kMaxFailures, error.what(),
                         retry ? "rebuilding media in existing WebRTC session" : "retry budget exhausted; closing client session only");
            if (!retry) session_running = false;
        };
#if !defined(REMOE_GDI_CAPTURE_HOST)
        const bool display_enabled = control_channel->supports_extension(remoe::SessionExtension::Displays);
        struct DisplayChoice { remoe::PhysicalDisplay target; bool virtual_display; std::uint32_t id = 0; };
        std::vector<DisplayChoice> display_choices;
        std::wstring selected_monitor;
        bool selected_virtual = false;
        displays::Mode last_physical_mode{};
        remoe::VirtualDisplayFallback fallback;
        std::vector<remoe::EncodedVideoFrame> display_key_frame;
        auto next_display_check = Clock::now();
        std::optional<displays::Request> pending_display;
        Clock::time_point display_deadline{};
        Clock::time_point display_frame_deadline{};
        Clock::time_point display_frame_retry{};
        bool enabling_virtual = false;

        const auto same_display = [](const std::wstring& a, const std::wstring& b) {
            return remoe::display_detail::same_display_name(a.c_str(), b.c_str());
        };
        const auto publish_displays = [&](std::uint32_t token, displays::Result result) {
            std::vector<displays::Target> rows;
            std::vector<displays::Mode> modes;
            std::uint16_t flags = display_locked ? displays::locked : 0;
            std::uint32_t active = 0;
            try {
                display_choices.clear();
                for (auto& target : remoe::enumerate_physical_displays())
                    display_choices.push_back({std::move(target), false});
                if (auto target = session_vdd.active()) display_choices.push_back({std::move(*target), true});
                const auto source = capture->source_name();
                std::vector<DisplayChoice> published;
                for (const auto& choice : display_choices) {
                    if (rows.size() >= displays::max_rows) break;
                    DEVMODEW mode{};
                    mode.dmSize = sizeof(mode);
                    if (!EnumDisplaySettingsW(choice.target.source_name.c_str(), ENUM_CURRENT_SETTINGS, &mode)) continue;
                    const displays::Mode size{mode.dmPelsWidth, mode.dmPelsHeight};
                    if (!displays::valid_mode(size)) continue;
                    if (std::any_of(published.begin(), published.end(), [&](const auto& entry) {
                            return same_display(entry.target.source_name, choice.target.source_name);
                        })) continue;
                    const auto id = display_ids.get(choice.target.monitor_path);
                    published.push_back({choice.target, choice.virtual_display, id});
                    rows.push_back({id, size, choice.virtual_display});
                    if (same_display(choice.target.source_name, source)) {
                        active = id;
                        if (selected_monitor.empty() && !display_locked) {
                            selected_monitor = choice.target.monitor_path;
                            selected_virtual = choice.virtual_display;
                            if (!vdd_instance.empty() && !selected_virtual) last_physical_mode = size;
                        }
                        if (choice.virtual_display && !display_locked && session_vdd.available()) {
                            modes = remoe::ManagedVirtualDisplay::modes(choice.target);
                            if (!modes.empty()) flags |= displays::can_resize_virtual;
                        }
                    }
                }
                display_choices.swap(published);
                if (!display_locked && session_vdd.available()) flags |= displays::can_open_virtual;
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Could not enumerate session displays: %s\n", error.what());
                display_choices.clear();
                rows.clear();
                modes.clear();
                active = 0;
                flags = display_locked ? displays::locked : 0;
                if (result == displays::Result::Ok && !display_generation) result = displays::Result::Unavailable;
            }
            const auto bytes = displays::encode_catalog(token, active, display_generation, result, flags,
                {encoded_width, encoded_height}, rows, modes);
            if (!control_channel->send_binary(bytes)) session_running = false;
        };

        const auto move_display = [&](const DisplayChoice& choice, bool restore_same_source = false,
                                      std::optional<displays::Mode> expected_mode = std::nullopt,
                                      bool automatic = false) {
            // Build both resources before committing. A stale monitor path is
            // resolved again inside DesktopCapture, never reinterpreted as an output index.
            const auto old_source = capture->source_name();
            if (!restore_same_source && same_display(old_source, choice.target.source_name)) return false;
            if (capture != initial_capture.get() && same_display(initial_capture->source_name(), choice.target.source_name))
                initial_capture->release_duplication();
            auto staged = std::make_unique<remoe::DesktopCapture>(0, choice.target.monitor_path,
                choice.virtual_display ? session_vdd.instance() : std::wstring{});
            auto* candidate_capture = staged.get();
            if (expected_mode && *expected_mode != displays::Mode{candidate_capture->width(), candidate_capture->height()})
                throw std::runtime_error("virtual display mode did not settle to the requested size");
            const auto width = scaled_dimension(candidate_capture->width(), settings.scale_percent);
            const auto height = scaled_dimension(candidate_capture->height(), settings.scale_percent);
            auto candidate = remoe::try_encoder_backends(encoder ? encoder->backend() : recovery_backend,
                [&](auto backend) {
                    return create_replacement_encoder(backend, candidate_capture->device(), width, height);
                }, report_encoder_fallback);
            candidate_capture->use_device(candidate->device());
            if (candidate_capture->acquire_frame(candidate->input_texture(), width, height, std::chrono::milliseconds(200))
                    != remoe::CaptureResult::Frame) {
                candidate->discard_input();
                throw std::runtime_error("selected display did not produce a first frame");
            }
            auto packets = candidate->encode(true);
            if (packets.empty() || packets.front().data.empty() || !packets.front().key_frame)
                throw std::runtime_error("selected display did not produce a key frame");

            std::lock_guard lock(input_mutex);
            if (automatic && display_request && display_request->op != displays::Op::List) return false;
            input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                if (desktop.available) release_remote_inputs(pressed_keys, pressed_buttons);
            });
            text_edit_chain.invalidate();
            encoder.swap(candidate);
            candidate.reset();
            selected_capture = std::move(staged);
            capture = candidate_capture;
            selected_monitor = choice.target.monitor_path;
            selected_virtual = choice.virtual_display;
            if (!vdd_instance.empty() && !selected_virtual) last_physical_mode = {capture->width(), capture->height()};
            encoded_width = width;
            encoded_height = height;
            resolution = remoe::ResolutionLadder({width, height}, settings.bitrate_bps);
            display_key_frame = std::move(packets);
            ++display_generation;
            display_frame_armed = false;
            display_frame_deadline = Clock::now() + std::chrono::seconds(12);
            display_frame_retry = {};
            display_frame_sent = false;
            display_resume_token = 0;
            display_input_paused = true;
            display_target_missing = false;
            capture_recovery = {};
            media_rebuild_pending = false;
            if (encoder_recovery.pending()) encoder_recovery.rebuilt();
            last_cursor_state.reset();
            return true;
        };
        const auto display_queue_idle = [&] {
            return control_channel->video_pacing_statistics().queued_packets == 0 &&
                   (!low_latency_video || control_channel->video_buffered_amount() == 0);
        };
        const auto end_fallback = [&](bool accepted, bool keep_virtual) {
            if (!accepted || !fallback.active()) return;
            if (keep_virtual) session_vdd.adopt(fallback_vdd);
            else fallback_vdd.restore();
            fallback.selected(accepted);
        };

        if (display_enabled) {
            {
                std::lock_guard lock(input_mutex);
                display_controls_ready = true;
            }
            publish_displays(0, displays::Result::Ok);
        }
#endif
        while (g_running && session_running && control_channel->is_open()) {
#if !defined(REMOE_GDI_CAPTURE_HOST)
            if (display_enabled) {
                const auto now = Clock::now();
                if (!pending_display) {
                    std::lock_guard lock(input_mutex);
                    pending_display = std::exchange(display_request, {});
                    if (pending_display) display_deadline = now + std::chrono::seconds(4);
                }
                // Monitor paths preserve identity even when Windows reuses a source name.
                if (!pending_display && !selected_monitor.empty() && !display_locked && now >= next_display_check) {
                    next_display_check = now + std::chrono::seconds(1);
                    try {
                        const auto physical = remoe::enumerate_physical_displays();
                        const auto current = std::find_if(physical.begin(), physical.end(), [&](const auto& target) {
                            return same_display(target.monitor_path, selected_monitor);
                        });
                        const auto vdd = selected_virtual ? session_vdd.active() : std::nullopt;
                        const bool attached = selected_virtual ? vdd && same_display(vdd->monitor_path, selected_monitor) :
                            current != physical.end();
                        {
                            std::lock_guard lock(input_mutex);
                            display_target_missing = !attached;
                        }
                        if (!vdd_instance.empty() && attached && !selected_virtual) {
                            DEVMODEW mode{};
                            mode.dmSize = sizeof(mode);
                            if (EnumDisplaySettingsW(current->source_name.c_str(), ENUM_CURRENT_SETTINGS, &mode) &&
                                displays::valid_mode({mode.dmPelsWidth, mode.dmPelsHeight}))
                                last_physical_mode = {mode.dmPelsWidth, mode.dmPelsHeight};
                        }
                        const auto original = std::find_if(physical.begin(), physical.end(), [&](const auto& target) {
                            return fallback.returns_to(target.monitor_path, same_display);
                        });
                        const bool open_fallback = remoe::VirtualDisplayFallback::should_open(
                            !vdd_instance.empty(), !selected_virtual, attached, !physical.empty());
                        if (original != physical.end()) {
                            if (display_key_frame.empty() && display_queue_idle() &&
                                move_display({*original, false}, true, std::nullopt, true)) {
                                end_fallback(true, false);
                                publish_displays(0, displays::Result::Ok);
                            }
                        } else if (display_key_frame.empty() &&
                                   (open_fallback || (selected_virtual && !attached && physical.empty())) &&
                                   session_vdd.available()) {
                            pending_display = displays::Request{displays::Op::OpenVirtual, 0, 0, 0};
                            display_deadline = now + std::chrono::seconds(4);
                        } else if (!attached && !physical.empty() && display_key_frame.empty() && display_queue_idle()) {
                            capture->release_duplication();
                            for (const auto& target : physical) {
                                try {
                                    if (move_display({target, false}, true, std::nullopt, true)) {
                                        end_fallback(true, false);
                                        publish_displays(0, displays::Result::Ok);
                                        break;
                                    }
                                } catch (const std::exception& error) {
                                    std::fprintf(stderr, "Could not recover on another display: %s\n", error.what());
                                }
                            }
                        }
                    } catch (const std::exception& error) {
                        std::fprintf(stderr, "Could not refresh display topology: %s\n", error.what());
                    }
                }

                if (pending_display) {
                    const auto command = *pending_display;
                    const bool automatic = command.token == 0;
                    const bool takeover = automatic && !selected_virtual;
                    auto& request_vdd = takeover || fallback.active() ? fallback_vdd : session_vdd;
                    bool finished = true;
                    bool changed = false;
                    auto result = displays::Result::Ok;
                    try {
                        bool manual_waiting = false;
                        if (automatic) {
                            std::lock_guard lock(input_mutex);
                            manual_waiting = display_request && display_request->op != displays::Op::List;
                        }
                        if (command.op == displays::Op::List) {
                            // Refresh inventory without changing the media target.
                        } else if (display_locked) {
                            result = displays::Result::Unavailable;
                        } else if (manual_waiting) {
                            result = displays::Result::Unavailable;
                        } else if (now >= display_deadline) {
                            result = displays::Result::Failed;
                        } else if (!display_queue_idle()) {
                            // Do not add more old-target frames while waiting for the queue to drain.
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            continue;
                        } else if (command.op == displays::Op::Select) {
                            const auto choice = std::find_if(display_choices.begin(), display_choices.end(),
                                [&](const auto& target) { return target.id == command.a; });
                            if (choice == display_choices.end()) result = displays::Result::Unavailable;
                            else changed = move_display(*choice, fallback.active() &&
                                                                choice->virtual_display != selected_virtual);
                        } else if (command.op == displays::Op::OpenVirtual) {
                            const auto target = request_vdd.active();
                            if (takeover && (target || !enabling_virtual) && !remoe::enumerate_physical_displays().empty()) {
                                result = displays::Result::Unavailable;
                                next_display_check = now;
                            } else if (target) {
                                if (!request_vdd.available()) {
                                    result = displays::Result::Unavailable;
                                } else {
                                    std::optional<displays::Mode> expected;
                                    std::wstring replaced;
                                    if (takeover) {
                                        replaced = selected_monitor;
                                        expected = remoe::VirtualDisplayFallback::match_mode(last_physical_mode,
                                            remoe::ManagedVirtualDisplay::modes(*target, false));
                                        if (expected && !request_vdd.resize(*expected, false))
                                            throw std::runtime_error("virtual display rejected the physical display mode");
                                    }
                                    if (display_target_missing) capture->release_duplication();
                                    changed = move_display({*target, true}, display_target_missing, expected, automatic);
                                    if (takeover) fallback.opened(changed, std::move(replaced));
                                }
                            } else if (enabling_virtual) {
                                finished = false;
                            } else if (!request_vdd.available()) {
                                result = displays::Result::Unavailable;
                            } else if (request_vdd.enable()) {
                                enabling_virtual = true;
                                finished = false;
                            } else {
                                result = displays::Result::Failed;
                            }
                        } else if (command.op == displays::Op::ResizeVirtual) {
                            const auto target = session_vdd.active();
                            if (!target || !same_display(capture->source_name(), target->source_name)) {
                                result = displays::Result::Unavailable;
                            } else {
                                const displays::Mode previous{capture->width(), capture->height()};
                                const displays::Mode requested{command.a, command.b};
                                if (requested != previous) {
                                    capture->release_duplication();
                                    if (!request_vdd.resize(requested)) {
                                        result = displays::Result::Unavailable;
                                    } else {
                                        try {
                                            changed = move_display({*target, true}, true, requested);
                                        } catch (const std::exception&) {
                                            try {
                                                if (!request_vdd.resize(previous, false)) throw std::runtime_error("virtual mode rollback failed");
                                                std::lock_guard lock(input_mutex);
                                                capture->reset_device();
                                                if (encoder) capture->use_device(encoder->device());
                                            } catch (const std::exception& error) {
                                                media_failed("restore virtual capture", error);
                                                session_running = false;
                                            }
                                            throw;
                                        }
                                    }
                                }
                            }
                        }
                    } catch (const std::exception& error) {
                        result = displays::Result::Failed;
                        std::fprintf(stderr, "Display request failed: %s\n", error.what());
                    }
                    if (finished) {
                        if (!changed && (takeover || (enabling_virtual && !fallback.active())))
                            request_vdd.restore();
                        if (!automatic && command.op != displays::Op::List)
                            end_fallback(result == displays::Result::Ok, selected_virtual);
                        pending_display.reset();
                        enabling_virtual = false;
                        if (!changed) {
                            std::lock_guard lock(input_mutex);
                            if (!display_request && display_key_frame.empty())
                                display_input_paused = false;
                        }
                        publish_displays(command.token, result);
                    }
                }

                if (!display_key_frame.empty()) {
                    bool armed;
                    std::uint32_t resumed = 0;
                    {
                        std::lock_guard lock(input_mutex);
                        armed = display_frame_armed;
                        if (display_frame_sent && display_resume_token && !display_request) {
                            resumed = display_resume_token;
                            display_input_paused = false;
                        }
                    }
                    if (resumed) {
                        display_key_frame.clear();
                        if (!control_channel->send_binary(displays::encode_resumed(resumed, display_generation)))
                            session_running = false;
                    } else if (now >= display_frame_deadline) {
                        std::fprintf(stderr, "Peer did not present the new display.\n");
                        session_running = false;
                        break;
                    } else {
                        if (armed && now >= display_frame_retry) {
                            const auto timestamp = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now - epoch).count());
                            bool sent = true;
                            for (const auto& packet : display_key_frame) {
                                if (!encoder_recovery.can_send(packet.key_frame, !packet.data.empty())) {
                                    sent = false;
                                    continue;
                                }
                                const auto result = low_latency_video
                                    ? send_webcodecs_packet(*control_channel, packet, frame_number++, timestamp, low_latency_buffer_limit)
                                    : send_packet(*control_channel, packet, timestamp);
                                note_encoder_send(packet, result);
                                if (result == VideoSendResult::Failed) session_running = false;
                                if (result != VideoSendResult::Sent) sent = false;
                            }
                            if (sent) {
                                std::lock_guard lock(input_mutex);
                                display_frame_sent = true;
                            }
                            display_frame_retry = now + std::chrono::milliseconds(500);
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        continue;
                    }
                }
                if (display_target_missing) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    continue;
                }
            }
            // Let an explicit display selection finish even when the old encoder is gone.
            if (encoder_recovery.pending()) {
                if (!encoder_recovery.ready(Clock::now())) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                try {
                    std::lock_guard lock(input_mutex);
                    encoder = remoe::try_encoder_backends(recovery_backend, [&](auto backend) {
                        std::unique_ptr<remoe::DesktopCapture> rebound;
                        auto* device = capture->device();
                        if (!device || FAILED(device->GetDeviceRemovedReason())) {
                            rebound = capture->reopen_same_output();
                            device = rebound->device();
                        }
                        auto candidate = create_replacement_encoder(backend, device, encoded_width, encoded_height);
                        if (!rebound && candidate->device() != device) rebound = capture->reopen_same_output();
                        if (rebound) {
                            rebound->use_device(candidate->device());
                            auto& owner = capture == initial_capture.get() ? initial_capture : selected_capture;
                            owner = std::move(rebound);
                            capture = owner.get();
                        }
                        return candidate;
                    }, report_encoder_fallback);
                    // Same codec, profile and size: resume in-band with a key frame.
                    encoder_recovery.rebuilt();
                    std::cout << "Rebuilt encoder: " << encoder->name() << '\n';
                } catch (const std::bad_alloc&) {
                    session_running = false;
                    break;
                } catch (const std::logic_error& error) {
                    std::fprintf(stderr, "Encoder rebuild rejected: %s\n", error.what());
                    session_running = false;
                    break;
                } catch (const std::exception& error) {
                    encoder_failed("rebuild", error);
                    continue;
                }
            }
#endif
            if (media_rebuild_pending) {
                if (!media_recovery.ready(Clock::now())) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                try {
                    // Input callbacks read capture geometry under input_mutex.
                    // Release the old encoder before replacing its D3D device.
                    std::lock_guard lock(input_mutex);
#if !defined(REMOE_GDI_CAPTURE_HOST)
                    if (encoder) recovery_backend = encoder->backend();
#endif
                    encoder.reset();
                    capture->reset_device();
#if !defined(REMOE_GDI_CAPTURE_HOST)
                    auto candidate = remoe::try_encoder_backends(recovery_backend, [&](auto backend) {
                        return create_replacement_encoder(backend, capture->device(), encoded_width, encoded_height);
                    }, report_encoder_fallback);
                    capture->use_device(candidate->device());
                    encoder = std::move(candidate);
#else
                    encoder = create_session_encoder(encoded_width, encoded_height);
#endif
                    first_input = true;
                    key_frame_requested = true;
                    media_rebuild_pending = false;
                    std::fprintf(stderr, "Media rebuilt; keeping transport, timestamps and frame sequence; requesting key frame.\n");
                } catch (const std::exception& error) {
                    media_failed("rebuild", error);
                    continue;
                }
            }
            // Desktop Duplication may block until the screen changes.  Do not
            // retain a deadline that became stale while acquire() was waiting:
            // otherwise the next burst of desktop updates is sent without any
            // pacing while the loop tries to catch up with the old schedule.
            const auto now = Clock::now();
            if (stream_status_v12 && now >= next_encode_report) {
                next_encode_report = now + std::chrono::seconds(1);
                reported_encode_time_us = encode_samples ? static_cast<std::uint32_t>((std::min)(
                    encode_elapsed_us / encode_samples,
                    std::uint64_t{(std::numeric_limits<std::uint32_t>::max)()})) : 0;
                encode_elapsed_us = 0;
                encode_samples = 0;
                if (!control_channel->send_stream_status(
                        settings.rate_control == remoe::protocol::VideoRateControl::Cbr
                            ? working_bitrate_bps : 0,
                        pacing_bitrate_bps, reported_encode_time_us)) {
                    session_running = false;
                    break;
                }
            }
            if (now >= next_adaptive_update) {
                next_adaptive_update = now + std::chrono::milliseconds(250);
                if (auto controller = current_adaptive_controller()) {
                    const auto pacing = control_channel->video_pacing_statistics();
                    const auto transport_stats = control_channel->statistics();
                    remoe::AdaptiveStreamController::LocalFeedback local;
                    local.queue_delay_ms = pacing.queue_delay_ms;
                    local.scheduler_lateness_ms = pacing.scheduler_lateness_ms;
                    local.dropped_batches = pacing.dropped_batches;
                    controller->observe_local(local);
                    if (transport_stats.round_trip_time) {
                        remoe::AdaptiveStreamController::NetworkFeedback rtt;
                        rtt.round_trip_time = transport_stats.round_trip_time;
                        controller->observe_network(rtt);
                    }
                    if (auto decision = controller->take_decision()) {
#if !defined(REMOE_GDI_CAPTURE_HOST)
                        resolution_budget = decision->media_bitrate_bps;
#endif
                        const auto old_bitrate = working_bitrate_bps;
                        if (can_reconfigure && decision->media_bitrate_bps != working_bitrate_bps) {
                            try {
                                can_reconfigure = encoder->reconfigure_bitrate(decision->media_bitrate_bps);
#if !defined(REMOE_GDI_CAPTURE_HOST)
                            } catch (const remoe::EncoderSessionFailure& error) {
                                can_reconfigure = false;
                                encoder_failed("bitrate reconfiguration", error);
#endif
                            } catch (const std::exception& error) {
                                can_reconfigure = false;
#if defined(REMOE_GDI_CAPTURE_HOST)
                                // Reset may have invalidated the encoder. Rebuild using the last
                                // accepted rate, then keep adapting capture without further resets.
                                media_failed("bitrate reconfiguration", error);
#else
                                std::fprintf(stderr, "Encoder bitrate rejected: %s\n", error.what());
#endif
                            }
                            if (can_reconfigure) {
                                working_bitrate_bps = decision->media_bitrate_bps;
                            } else {
                                std::cerr << "Encoder cannot update CBR; using capture FPS fallback\n";
                            }
                        }
                        const auto capture_fps = can_reconfigure ? decision->capture_fps :
                            controller->fallback_fps(*decision, working_bitrate_bps);
                        frame_interval = std::chrono::microseconds(1'000'000 / capture_fps);
                        // Keep enough burst capacity for frames from a fixed-rate driver.
                        // StreamStatus always describes the actual encoder, never an estimate.
                        if (can_reconfigure) pacing_bitrate_bps = decision->pacing_bitrate_bps;
                        if (!control_channel->update_video_pacing(pacing_bitrate_bps,
                                can_reconfigure ? decision->pacing_interval : std::chrono::milliseconds(2))) {
                            std::cerr << "Adaptive bitrate failed to update RTP pacing\n";
                            session_running = false;
                            break;
                        }
                        if (decision->force_key_frame) key_frame_requested = true;
                        std::cout << "Adaptive media rate: "
                                  << working_bitrate_bps / 1'000'000.0 << " Mbps; capture cap "
                                  << capture_fps << " fps; pacer " << pacing_bitrate_bps / 1'000'000.0
                                  << " Mbps (" << decision->reason << ")\n";
                        if (stream_status_enabled && old_bitrate != working_bitrate_bps &&
                            !control_channel->send_stream_status(working_bitrate_bps,
                                                                 pacing_bitrate_bps, reported_encode_time_us)) {
                            session_running = false;
                            break;
                        }
                        if (media_rebuild_pending) continue;
#if !defined(REMOE_GDI_CAPTURE_HOST)
                        if (encoder_recovery.pending()) continue;
#endif
                    }
#if !defined(REMOE_GDI_CAPTURE_HOST)
                    // The native decoder uses the repair path. A standard RTP
                    // peer can instead opt in to in-band AV1 sequence changes.
                    const bool native_resize = video_codec == remoe::VideoCodec::AV1 && control_channel->has_video_repair();
                    const bool rtp_resize = adaptive_rtp_size && !native_resize && !pending_display &&
                        !capture_recovery.recovering() && pacing.queued_packets == 0;
                    if (!encoder_recovery.needs_key_frame() && (native_resize || rtp_resize)) {
                        const auto resize_budget = native_resize ? resolution_budget : working_bitrate_bps;
                        if (const auto size = resolution.poll(resize_budget, now)) {
                            try {
                                std::lock_guard lock(input_mutex);
                                auto candidate = remoe::try_encoder_backends(encoder->backend(), [&](auto backend) {
                                    return create_replacement_encoder(backend, capture->device(), size->width, size->height);
                                }, report_encoder_fallback);
                                capture->use_device(candidate->device());
                                std::vector<remoe::EncodedVideoFrame> first_packets;
                                auto timestamp = std::uint64_t{0};
                                if (rtp_resize) {
                                    // Reopen duplication to get an initial frame even on a static desktop.
                                    // Keep the old encoder if capture or the new AV1 sequence is not ready.
                                    capture->release_duplication();
                                    if (capture->acquire_frame(candidate->input_texture(), size->width, size->height,
                                            std::chrono::milliseconds(200)) != remoe::CaptureResult::Frame) {
                                        candidate->discard_input();
                                        throw std::runtime_error("adaptive resize did not produce a first frame");
                                    }
                                    timestamp = static_cast<std::uint64_t>(std::chrono::duration_cast<
                                        std::chrono::microseconds>(Clock::now() - epoch).count());
                                    first_packets = candidate->encode(true);
                                    if (first_packets.empty() || !first_packets.front().key_frame ||
                                            remoe::av1_sequence_header(first_packets.front().data).empty()) {
                                        throw std::runtime_error("adaptive resize did not produce an AV1 sequence with a key frame");
                                    }
                                }
                                encoder.swap(candidate);
                                encoded_width = size->width;
                                encoded_height = size->height;
                                resolution.applied();
                                if (rtp_resize) {
                                    first_input = false;
                                    for (const auto& packet : first_packets) {
                                        if (send_packet(*control_channel, packet, timestamp) != VideoSendResult::Sent) {
                                            session_running = false;
                                            break;
                                        }
                                    }
                                    if (!session_running) break;
                                } else {
                                    key_frame_requested = true;
                                }
                                std::cout << "Adaptive AV1 resolution: " << encoded_width
                                          << 'x' << encoded_height << '\n';
                            } catch (const std::exception& error) {
                                resolution.disable();
                                std::cerr << "Adaptive resize disabled: " << error.what() << '\n';
                                try {
                                    std::lock_guard lock(input_mutex);
                                    capture->use_device(encoder->device());
                                } catch (const std::exception& restore_error) {
                                    media_failed("restore capture device", restore_error);
                                    continue;
                                }
                            }
                        }
                    }
#endif
                }
            }
            if (now > next_frame) next_frame = now;
            std::this_thread::sleep_until(next_frame);
            next_frame += frame_interval;


            if (cursor_state_enabled) {
                const bool refresh_requested =
                    cursor_state_refresh_requested.exchange(false);
                std::optional<remoe::protocol::CursorState> cursor_state;
                input_thread.run([&](remoe::InputDesktopThread::State desktop) {
                    if (desktop.available) cursor_state = query_cursor_state(
                        capture->left(), capture->top(), capture->width(), capture->height());
                });
                // Clear the previous position while the input desktop cannot be queried.
                // Use the normal change filter so an outage emits one hidden report.
                if (!cursor_state) cursor_state.emplace();
                const bool changed =
                    (refresh_requested || !last_cursor_state ||
                     cursor_state->flags != last_cursor_state->flags ||
                     cursor_state->x != last_cursor_state->x ||
                     cursor_state->y != last_cursor_state->y);
                if (changed) {
                    cursor_state->sequence = outbound_cursor_sequence++;
                    if (!send_cursor_state(*control_channel, *cursor_state)) {
                        session_running = false;
                        break;
                    }
                    last_cursor_state = *cursor_state;
                }
            }

            const auto pacing_state = control_channel->video_pacing_statistics();
            // Fixed-quality frames have no bitrate bound and may individually
            // exceed the nominal pacer queue. Finish the current complete frame
            // before capturing the newest desktop state. No key frame is needed:
            // frames skipped before encoding create no RTP or decoder gap.
            if ((!low_latency_video &&
                 settings.rate_control == remoe::protocol::VideoRateControl::FixedQuality &&
                 pacing_state.queued_packets != 0) ||
                (!low_latency_video && pacing_state.queue_delay_ms >= 100.0) ||
                (low_latency_video &&
                 control_channel->video_buffered_amount() > low_latency_buffer_limit)) {
                continue;
            }
#if !defined(REMOE_GDI_CAPTURE_HOST)
            if (encoder_recovery.needs_key_frame() && !low_latency_video && pacing_state.queued_packets != 0) continue;
            // No encoder surface is checked out between capture probes.
            const auto probe = capture_recovery.probe(Clock::now(),
                g_running && session_running && control_channel->is_open());
            if (probe == remoe::DdCaptureRecovery::Probe::Stop) break;
            if (probe == remoe::DdCaptureRecovery::Probe::Wait) continue;
#endif
            std::vector<remoe::EncodedVideoFrame> packets;
            std::int64_t timestamp = 0;
            try {
#if defined(REMOE_GDI_CAPTURE_HOST)
            const auto result = capture->acquire_frame(std::chrono::milliseconds(100));
#else
            ID3D11Texture2D* texture = nullptr;
            if (!run_encoder("input surface", [&] { texture = encoder->input_texture(); })) continue;
            const auto result = capture->acquire_frame(texture, encoded_width, encoded_height,
                                                      std::chrono::milliseconds(100));
#endif
            if (result != remoe::CaptureResult::Frame) {
#if defined(REMOE_GDI_CAPTURE_HOST)
                if (result == remoe::CaptureResult::Unavailable && !capture_unavailable) {
                    std::fprintf(stderr, "Desktop capture temporarily unavailable; waiting for recovery.\n");
                    capture_unavailable = true;
                }
#else
                encoder->discard_input();
                if (!capture_recovery.recovering() && result != remoe::CaptureResult::NoFrame) {
                    std::fprintf(stderr, "Desktop capture %s; backing off capture probes.\n",
                                 result == remoe::CaptureResult::InvalidFrame ? "dropped an invalid frame" : "temporarily unavailable");
                }
                if (capture_recovery.observe(result, Clock::now()) ==
                    remoe::DdCaptureRecovery::Action::RecreateDuplication) {
                    capture->release_duplication();
                }
#endif
                continue;
            }
#if defined(REMOE_GDI_CAPTURE_HOST)
            capture_unavailable = false;
#endif
            if (capture->take_recovered()) key_frame_requested = true;
            // Timestamp the completed capture, before encoding and RTP pacing,
            // so WebRTC's captureTime-based telemetry covers the entire media
            // pipeline instead of starting after the encoder has finished.
            timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now() - epoch).count();

            bool force_key_frame = first_input || key_frame_requested.exchange(false);
#if !defined(REMOE_GDI_CAPTURE_HOST)
            force_key_frame = force_key_frame || encoder_recovery.needs_key_frame();
#endif
            first_input = false;
            const auto before_encode = stream_status_v12 ? Clock::now() : Clock::time_point{};
#if defined(REMOE_GDI_CAPTURE_HOST)
            packets = encoder->encode(
                std::span<const std::uint8_t>(
                    capture->pixels(),
                    static_cast<std::size_t>(capture->stride()) * capture->height()),
                capture->width(), capture->height(), capture->stride(), force_key_frame);
#else
            if (!run_encoder("frame submission", [&] { packets = encoder->encode(force_key_frame); })) continue;
#endif
            if (stream_status_v12) {
                // Time the encoder call only; never include capture or pacing.
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    Clock::now() - before_encode).count();
                encode_elapsed_us += static_cast<std::uint64_t>(elapsed > 0 ? elapsed : 1);
                ++encode_samples;
            }
            } catch (const std::exception& error) {
                media_failed("capture/encode", error);
                continue;
            }
            if (media_recovery.failures()) std::fprintf(stderr, "Media frame recovered in existing WebRTC session.\n");
            media_recovery.succeeded();
#if !defined(REMOE_GDI_CAPTURE_HOST)
            if (capture_recovery.observe(remoe::CaptureResult::Frame, Clock::now()) ==
                remoe::DdCaptureRecovery::Action::Stabilized) {
                std::fprintf(stderr, "Desktop capture stabilized in existing WebRTC session.\n");
            }
#endif
            bool failed = false;
            for (const auto& packet : packets) {
#if !defined(REMOE_GDI_CAPTURE_HOST)
                if (!encoder_recovery.can_send(packet.key_frame, !packet.data.empty())) continue;
#endif
                const auto result = low_latency_video
                    ? send_webcodecs_packet(*control_channel, packet, frame_number++,
                          static_cast<std::uint64_t>(timestamp), low_latency_buffer_limit)
                    : send_packet(*control_channel, packet,
                          static_cast<std::uint64_t>(timestamp));
#if !defined(REMOE_GDI_CAPTURE_HOST)
                note_encoder_send(packet, result);
#endif
                if (result == VideoSendResult::Dropped) {
                    key_frame_requested = true;
                } else if (result == VideoSendResult::Failed) {
                    failed = true;
                    break;
                }
            }
            if (failed) {
                std::fprintf(stderr, "Video send failed; ending client session (not restarting worker).\n");
                session_running = false;
                break;
            }
        }
        session_running = false;
#if !defined(REMOE_GDI_CAPTURE_HOST)
        confirmed_files.disconnect();
        if (confirmed_file_worker.joinable()) {
            confirmed_file_worker.request_stop();
            confirmed_file_worker.join();
        }
#endif
        download_worker.request_stop();
        download_worker.join();
        clipboard_monitor.request_stop();
        clipboard_monitor.join();
        if (audio_worker.joinable()) {
            audio_worker.request_stop();
            audio_worker.join();
        }
        control_channel->close();
        {
            std::lock_guard lock(adaptive_controller_mutex);
            adaptive_controller.reset();
        }
        {
            std::lock_guard lock(input_mutex);
            input_thread.run([&](remoe::InputDesktopThread::State) {
                release_remote_inputs(pressed_keys, pressed_buttons);
            });
        }
        try { if (encoder) encoder->drain(); }
        catch (const std::exception& error) {
            std::fprintf(stderr, "Discarding failed encoder drain after disconnect: %s\n", error.what());
        }
#if !defined(REMOE_GDI_CAPTURE_HOST)
        // In-session selection is never inherited by a new (including legacy) peer.
        if (selected_capture) {
            encoder.reset();
            selected_capture.reset();
        }
        capture = initial_capture.get();
        fallback_vdd.restore();
        session_vdd.restore();
#endif
        std::cout << "Client disconnected\n";
    }
    return 0;
}

int run_service_worker(const Options& options, const std::wstring& stop_event_name) {
    remoe::initialize_service_worker_log();
    HANDLE stop_event = OpenEventW(SYNCHRONIZE, FALSE, stop_event_name.c_str());
    if (!stop_event) {
        throw std::runtime_error("OpenEventW(service stop) failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    HANDLE finished_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!finished_event) {
        const DWORD error = GetLastError();
        CloseHandle(stop_event);
        throw std::runtime_error("CreateEventW(worker finished) failed, Win32 error " +
                                 std::to_string(error));
    }

    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
    std::cout << "Service worker running as LocalSystem in interactive session "
              << session_id << '\n';

    std::thread stop_watcher([stop_event, finished_event] {
        HANDLE events[] = {stop_event, finished_event};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0) {
            std::fprintf(stderr, "Worker received stop request from service broker; pid=%lu tick=%llu\n",
                         GetCurrentProcessId(), GetTickCount64());
            g_running = false;
        }
    });

    try {
        const int result = run(options);
        SetEvent(finished_event);
        stop_watcher.join();
        CloseHandle(finished_event);
        CloseHandle(stop_event);
        return result;
    } catch (...) {
        SetEvent(finished_event);
        stop_watcher.join();
        CloseHandle(finished_event);
        CloseHandle(stop_event);
        throw;
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 1 && (std::string_view(argv[1]) == remoe::user_file_clipboard::kMode ||
                         std::string_view(argv[1]) == remoe::user_file_clipboard::kPickerMode)) {
            if (argc != 4) return 2;
            const bool pick = std::string_view(argv[1]) == remoe::user_file_clipboard::kPickerMode;
            if (pick && remoe::is_running_as_local_system()) return 2;
            return remoe::user_file_clipboard::run_reader(argv[2], argv[3], pick);
        }
        if (has_argument(argc, argv, "--list-displays")) {
            if (argc != 2) throw std::runtime_error("--list-displays must be used on its own");
            return print_physical_displays();
        }
        const bool display_panel = has_argument(argc, argv, "--display-panel");
        if (display_panel) {
#if defined(REMOE_GDI_CAPTURE_HOST)
            throw std::runtime_error("--display-panel is available on the Desktop Duplication Host only");
#else
            for (const auto* incompatible : {"--output", "--check-encoder", "--repair", "--install-service",
                                             "--uninstall-service", "--service", "--system-worker",
                                             "--service-stop-event", "--install-firewall-rule"}) {
                if (has_argument(argc, argv, incompatible)) {
                    throw std::runtime_error(std::string("--display-panel cannot be combined with ") + incompatible);
                }
            }
            if (remoe::is_running_as_local_system()) {
                throw std::runtime_error("--display-panel is for an interactive Windows user only");
            }
#endif
        }
        for (int index = 1; index < argc; ++index) {
            if (std::string_view(argv[index]) == "--install-firewall-rule") {
                return install_firewall_rule();
            }
        }
        if (relaunch_as_admin_if_requested()) return 0;

        const bool install_service = has_argument(argc, argv, "--install-service");
        const bool uninstall_service = has_argument(argc, argv, "--uninstall-service");
        const bool service_process = has_argument(argc, argv, "--service");
        const bool system_worker = has_argument(argc, argv, "--system-worker");
        const int internal_modes = static_cast<int>(install_service) +
            static_cast<int>(uninstall_service) + static_cast<int>(service_process) +
            static_cast<int>(system_worker);
        if (internal_modes > 1) {
            throw std::runtime_error("service management modes cannot be combined");
        }

        if (uninstall_service) return remoe::uninstall_host_service();
        if (install_service) {
            const Options options = parse_options(argc, argv);
            if (options.check_encoder || options.repair || options.legacy_invite) {
                throw std::runtime_error(
                    "--install-service cannot be combined with --check-encoder, --repair, "
                    "or --legacy-invite");
            }
            return remoe::install_host_service(service_worker_arguments());
        }
        if (service_process) {
            if (!remoe::is_running_as_local_system()) {
                throw std::runtime_error("the internal --service mode must be started by Windows SCM");
            }
            return remoe::run_host_service(service_worker_arguments());
        }

        Options options = parse_options(argc, argv);
#if !defined(REMOE_GDI_CAPTURE_HOST)
        if (display_panel) {
            auto selected = remoe::show_host_display_panel(options.physical_display, options.manage_vdd,
                options.vdd_device, options.clipboard_history);
            if (!selected) return 0;
            options.physical_display = selected->physical_display;
            options.panel_display_monitor_path = std::move(selected->monitor_path);
            options.vdd_device = std::move(selected->vdd_device);
            options.manage_vdd = !options.vdd_device.empty();
            options.clipboard_history = selected->clipboard_history;
            options.send_system_audio = selected->send_system_audio;
            options.file_clipboard_mode = selected->file_clipboard_mode;
        }
#endif
        if (system_worker) {
            if (!remoe::is_running_as_local_system()) {
                throw std::runtime_error("the service worker is not running as LocalSystem");
            }
            const auto stop_event = service_stop_event_argument();
            if (!stop_event) {
                throw std::runtime_error("the service worker stop event is missing");
            }
            return run_service_worker(options, *stop_event);
        }
        return run(options);
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
    }
    return 1;
}
