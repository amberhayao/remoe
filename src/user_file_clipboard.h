#pragma once

#include <Windows.h>
#include <wtsapi32.h>
#include <commdlg.h>
#include <userenv.h>

#include "file_clipboard.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <charconv>
#include <cstdint>
#include <exception>
#include <memory>
#include <string_view>

namespace remoe {
// Only used by an interactive Host, never by the session-0 broker.
// Run the read in a process with the logged-on user's primary token: impersonating
// the existing SYSTEM process does not give it that process's clipboard view.
namespace user_file_clipboard {
inline constexpr std::string_view kMode = "--internal-user-file-clipboard";
inline constexpr std::string_view kPickerMode = "--internal-user-file-picker";
struct CloseHandleOnExit {
    void operator()(void* handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

// A foreground Host can be elevated for input, but a clipboard path is not
// permission to read as administrator. Use only the same user’s filtered token.
inline bool needs_user_reader() noexcept {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return true;
    Handle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    return !GetTokenInformation(raw, TokenElevation, &elevation, sizeof(elevation), &size) ||
           elevation.TokenIsElevated != 0;
}
struct Reply {
    DWORD sequence = 0;
    DWORD count = 0;
    std::array<wchar_t, 4096> path{};
};
struct Capture {
    DWORD sequence;
    std::filesystem::path path;
    Handle user_token;
};

inline bool on_default_desktop() noexcept {
    const HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[32]{};
    DWORD needed = 0;
    const bool ok = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed)
        && _wcsicmp(name, L"Default") == 0;
    CloseDesktop(desktop);
    return ok;
}
template <typename T> bool parse_number(std::string_view text, T& value) noexcept {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

// No networking, service commands, or writes to the clipboard in this mode.
inline int run_reader(std::string_view output, std::string_view sequence, bool pick) {
    std::uintptr_t pipe_value = 0;
    DWORD requested = 0;
    if (!parse_number(output, pipe_value) || !pipe_value || !parse_number(sequence, requested)) return 2;
    const HANDLE pipe = reinterpret_cast<HANDLE>(pipe_value);
    if (GetFileType(pipe) != FILE_TYPE_PIPE || !on_default_desktop() ||
        (!pick && GetClipboardSequenceNumber() != requested)) return 2;
    Reply reply;
    if (pick) {
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.lpstrTitle = L"remoe · 选择要下载到客户端的文件";
        dialog.lpstrFilter = L"所有文件\0*.*\0";
        dialog.lpstrFile = reply.path.data();
        dialog.nMaxFile = static_cast<DWORD>(reply.path.size());
        dialog.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                       OFN_DONTADDTORECENT | OFN_NODEREFERENCELINKS;
        if (!GetOpenFileNameW(&dialog) || !on_default_desktop()) return 3;
        reply.count = static_cast<DWORD>(wcslen(reply.path.data()));
    } else {
        const auto file = read_clipboard_file({}, &reply.sequence);
        if (!file || !on_default_desktop() || reply.sequence != GetClipboardSequenceNumber()) return 3;
        const auto& name = file->native();
        if (!name.empty() && name.size() < reply.path.size()) {
            reply.count = static_cast<DWORD>(name.size());
            std::copy(name.begin(), name.end(), reply.path.begin());
        }
    }
    if (!reply.count) return 3;
    DWORD written = 0;
    return WriteFile(pipe, &reply, sizeof(reply), &written, nullptr) && written == sizeof(reply) ? 0 : 4;
}

// A picker may stay open while the remote user navigates. Only the download
// worker waits for it. Clipboard probes retain their original short timeout.
inline std::optional<Capture> capture(DWORD session, DWORD sequence, const FileClipboardLog& log,
                                      const std::function<bool()>& keep_picking = {}, bool service = true) {
    const bool pick = static_cast<bool>(keep_picking);
    const auto fail = [&](const char* stage, DWORD error) -> std::optional<Capture> {
        log_file_clipboard(log, stage, {}, error);
        return std::nullopt;
    };
    HANDLE raw_token = nullptr;
    if (!session || !(service ? WTSQueryUserToken(session, &raw_token) :
            OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw_token)))
        return fail("user_capture_token_failed", GetLastError());
    Handle token(raw_token);
    TOKEN_ELEVATION elevation{};
    DWORD info_size = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &info_size))
        return fail("user_capture_identity_unknown", GetLastError());
    const bool restricted_child = elevation.TokenIsElevated != 0;
    if (restricted_child) {
        TOKEN_LINKED_TOKEN filtered{};
        if (!GetTokenInformation(token.get(), TokenLinkedToken, &filtered, sizeof(filtered), &info_size))
            return fail("user_capture_no_limited_token", GetLastError());
        token.reset(filtered.LinkedToken);
        if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &info_size) ||
            elevation.TokenIsElevated) return fail("user_capture_elevated", ERROR_ACCESS_DENIED);
    }
    // Explicit application path; no shell or user-selected input in the command line.
    std::wstring exe(32768, L'\0');
    const DWORD chars = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (!chars || chars >= exe.size()) return fail("user_capture_executable_failed", GetLastError());
    exe.resize(chars);
    wchar_t system[MAX_PATH]{};
    const UINT dir_chars = GetSystemDirectoryW(system, MAX_PATH);
    if (!dir_chars || dir_chars >= MAX_PATH) return fail("user_capture_directory_failed", GetLastError());
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE raw_read = nullptr, raw_write = nullptr;
    if (!CreatePipe(&raw_read, &raw_write, &inherit, 65536)) return fail("user_capture_pipe_failed", GetLastError());
    Handle read(raw_read), write(raw_write);
    if (!SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0))
        return fail("user_capture_pipe_failed", GetLastError());
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return fail("user_capture_attributes_failed", GetLastError());
    auto storage = std::make_unique<std::byte[]>(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
        return fail("user_capture_attributes_failed", GetLastError());
    struct EndAttributes {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~EndAttributes() { DeleteProcThreadAttributeList(value); }
    } end_attributes{attributes};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   &raw_write, sizeof(raw_write), nullptr, nullptr))
        return fail("user_capture_attributes_failed", GetLastError());
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    wchar_t desktop[] = L"winsta0\\default";
    startup.StartupInfo.lpDesktop = desktop;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    // An explicit, minimal process environment avoids forwarding broker/service variables.
    const std::wstring root = std::filesystem::path(system).parent_path().native();
    std::wstring env = L"SystemRoot=" + root;
    env.append(2, L'\0');
    std::wstring command = L"\"" + exe + (pick ? L"\" --internal-user-file-picker " : L"\" --internal-user-file-clipboard ") +
        std::to_wstring(reinterpret_cast<std::uintptr_t>(raw_write)) + L" " + std::to_wstring(sequence);
    void* user_env = nullptr;
    if (pick && !CreateEnvironmentBlock(&user_env, token.get(), FALSE))
        return fail("picker_environment_failed", GetLastError());
    const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW |
                        (pick ? NORMAL_PRIORITY_CLASS : IDLE_PRIORITY_CLASS);
    const BOOL started = service || restricted_child
        ? CreateProcessAsUserW(token.get(), exe.c_str(), command.data(), nullptr, nullptr, TRUE, flags,
                               pick ? user_env : env.data(), system, &startup.StartupInfo, &process)
        : CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, flags,
                         user_env, system, &startup.StartupInfo, &process);
    const DWORD start_error = GetLastError();
    if (user_env) DestroyEnvironmentBlock(user_env);
    if (!started) return fail("user_capture_start_failed", start_error);
    Handle reader(process.hProcess), thread(process.hThread);
    write.reset();
    DWORD wait;
    do {
        wait = WaitForSingleObject(reader.get(), pick ? 100 : 1200);
    } while (pick && wait == WAIT_TIMEOUT && keep_picking());
    if (wait != WAIT_OBJECT_0) {
        const DWORD error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        TerminateProcess(reader.get(), 1);
        return fail("user_capture_wait_failed", error);
    }
    DWORD exit = 0;
    if (!GetExitCodeProcess(reader.get(), &exit)) return fail("user_capture_status_failed", GetLastError());
    if (exit != 0) return fail(exit == 3 ? "user_capture_no_file" : "user_capture_reader_failed", exit);
    Reply reply;
    DWORD available = 0, received = 0;
    // Check availability first: never block on a pipe held open by another process.
    if (!PeekNamedPipe(read.get(), nullptr, 0, nullptr, &available, nullptr) || available != sizeof(reply)
        || !ReadFile(read.get(), &reply, sizeof(reply), &received, nullptr) || received != sizeof(reply)
        || !reply.count || reply.count >= reply.path.size() || reply.path[reply.count] != L'\0' ||
        std::wstring_view(reply.path.data(), reply.count).find(L'\0') != std::wstring_view::npos)
        return fail("user_capture_reply_failed", ERROR_INVALID_DATA);
    log_file_clipboard(log, "user_capture_read");
    return Capture{reply.sequence, std::wstring_view(reply.path.data(), reply.count), std::move(token)};
}

template<class Transfer>
inline void offer_as_user(Transfer& transfer, const Capture& file, const FileClipboardLog& log) {
    if (!file.path.is_absolute()) {
        log_file_clipboard(log, "user_capture_relative_path");
        return;
    }
    if (!ImpersonateLoggedOnUser(file.user_token.get())) {
        log_file_clipboard(log, "user_capture_impersonation_failed", {}, GetLastError());
        return;
    }
    struct Revert {
        // RevertToSelf failure must never leave the agent impersonating on the
        // shared input thread. Exit instead of processing input at the wrong IL.
        ~Revert() { if (!RevertToSelf()) std::terminate(); }
    } revert;
    // Both filesystem checks and opening the stream run with the user token.
    transfer.offer(file.path);
}
} // namespace user_file_clipboard
} // namespace remoe
