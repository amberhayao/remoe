#include "file_clipboard.h"
#include <Windows.h>
#include <shellapi.h>
#include <shlobj_core.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <utility>
#include <stdexcept>

namespace remoe {
namespace {
bool open_files_clipboard(HWND owner, DWORD& error) {
    for (int i = 0; i < 5; ++i) {
        if (OpenClipboard(owner)) return true;
        error = GetLastError();
        Sleep(5);
    }
    return false;
}
bool create_cache_directory(const wchar_t* path) {
    // LocalSystem workers must publish a file the interactive user's Explorer
    // can read, without making private clipboard contents readable by everyone.
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    const auto user_info = [](HANDLE handle) {
        DWORD needed = 0;
        GetTokenInformation(handle, TokenUser, nullptr, 0, &needed);
        std::vector<std::uint8_t> info(needed);
        if (!GetTokenInformation(handle, TokenUser, info.data(), needed, &needed)) info.clear();
        return info;
    };
    auto info = user_info(token); CloseHandle(token);
    if (info.empty()) return false;
    bool system = IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid, WinLocalSystemSid) != FALSE;
    if (system) {
        DWORD session = 0;
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !WTSQueryUserToken(session, &token)) return false;
        info = user_info(token); CloseHandle(token);
        if (info.empty()) return false;
    }
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid, &sid)) return false;
    std::wstring acl = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;";
    acl += system ? L"GRGX" : L"FA";
    acl += L";;;"; acl += sid; acl += L")"; LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) return false;
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    const bool created = CreateDirectoryW(path, &attributes) != FALSE;
    LocalFree(descriptor); return created;
}
std::wstring wide_name(std::string_view s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
}
bool safe_clipboard_filename(std::string_view name) {
    if (name.empty() || name.size() > 240 || name.back() == '.' || name.back() == ' ') return false;
    for (unsigned char c : name) if (c < 32 || c == 127 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) return false;
    auto wide = wide_name(name);
    if (wide.empty()) return false;
    // Reject Win32 device aliases, including superscript COM/LPT aliases.
    std::wstring stem = wide.substr(0, wide.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    for (auto& c : stem) c = static_cast<wchar_t>(towupper(c));
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" || stem == L"CONIN$" || stem == L"CONOUT$") return false;
    if (stem.size() == 4 && (stem.substr(0, 3) == L"COM" || stem.substr(0, 3) == L"LPT") &&
        ((stem[3] >= L'0' && stem[3] <= L'9') || stem[3] == 0xB9 || stem[3] == 0xB2 || stem[3] == 0xB3)) return false;
    return true;
}
void log_file_clipboard(const FileClipboardLog& log, const char* stage,
                        FileClipboardHeader h, unsigned long error) noexcept {
    if (!log) return;
    try {
        char line[192];
        const int n = std::snprintf(line, sizeof(line),
            "File clipboard: %s id=%u bytes=%llu offset=%llu code=%lu kind=%u", stage, h.id,
            static_cast<unsigned long long>(h.size), static_cast<unsigned long long>(h.offset), error, h.kind);
        if (n > 0 && static_cast<std::size_t>(n) < sizeof(line)) log({line, static_cast<std::size_t>(n)});
    } catch (...) {} // Diagnostics cannot interrupt a transfer.
}
bool clipboard_has_files() { return IsClipboardFormatAvailable(CF_HDROP) != FALSE; }
std::optional<std::filesystem::path> read_clipboard_file(const FileClipboardLog& log, DWORD* captured_sequence) {
    log_file_clipboard(log, "capture_detected");
    if (!clipboard_has_files()) {
        log_file_clipboard(log, "capture_format_gone"); return {};
    }
    DWORD error = 0;
    if (!open_files_clipboard(nullptr, error)) {
        log_file_clipboard(log, "capture_open_failed", {}, error); return {};
    }
    const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    error = drop ? 0 : GetLastError();
    const UINT count = drop ? DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) : 0;
    std::optional<std::filesystem::path> result;
    if (drop && count == 1) {
        const UINT n = DragQueryFileW(drop, 0, nullptr, 0);
        if (n && n < 32768) {
            std::wstring path(n + 1, L'\0');
            if (DragQueryFileW(drop, 0, path.data(), n + 1) == n) { path.resize(n); result = path; }
        }
    }
    if (captured_sequence) *captured_sequence = GetClipboardSequenceNumber();
    CloseClipboard();
    log_file_clipboard(log, result ? "capture_read" : !drop ? "capture_data_failed" :
                       count != 1 ? "capture_not_single_file" : "capture_path_failed", {}, error);
    return result;
}
bool write_clipboard_file(const std::filesystem::path& path, const FileClipboardLog& log,
                          FileClipboardHeader h, HWND owner) {
    const auto w = path.wstring();
    const auto bytes = sizeof(DROPFILES) + (w.size() + 2) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!data) { log_file_clipboard(log, "publish_alloc_failed", h, GetLastError()); return false; }
    auto* drop = static_cast<DROPFILES*>(GlobalLock(data));
    if (!drop) {
        const auto error = GetLastError(); GlobalFree(data);
        log_file_clipboard(log, "publish_lock_failed", h, error); return false;
    }
    drop->pFiles = sizeof(DROPFILES); drop->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(drop) + sizeof(DROPFILES), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(data);
    // A real owner is required: OpenClipboard(nullptr) followed by
    // EmptyClipboard leaves no owner and SetClipboardData fails.
    const bool temporary_owner = !owner;
    if (temporary_owner) {
        owner = CreateWindowExW(0, L"STATIC", L"remoe-file-clipboard", 0,
                               0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (!owner) {
        const auto error = GetLastError(); GlobalFree(data);
        log_file_clipboard(log, "publish_owner_failed", h, error); return false;
    }
    DWORD error = 0;
    if (!open_files_clipboard(owner, error)) {
        if (temporary_owner) DestroyWindow(owner);
        GlobalFree(data);
        log_file_clipboard(log, "publish_open_failed", h, error); return false;
    }
    const bool emptied = EmptyClipboard() != FALSE;
    const bool ok = emptied && SetClipboardData(CF_HDROP, data);
    error = ok ? 0 : GetLastError();
    CloseClipboard();
    if (temporary_owner) DestroyWindow(owner);
    if (!ok) GlobalFree(data);
    log_file_clipboard(log, ok ? "publish_ok" : emptied ? "publish_set_failed" : "publish_empty_failed", h, error);
    return ok;
}
std::vector<std::uint8_t> make_file_clipboard_message(FileClipboardHeader h, std::span<const std::uint8_t> payload) {
    h.payload_size = static_cast<std::uint32_t>(payload.size());
    std::vector<std::uint8_t> bytes(sizeof(h) + payload.size());
    std::memcpy(bytes.data(), &h, sizeof(h));
    if (!payload.empty()) std::memcpy(bytes.data() + sizeof(h), payload.data(), payload.size());
    return bytes;
}
FileClipboardTransfer::FileClipboardTransfer(FileClipboardLog log) : log_(std::move(log)) {}
FileClipboardTransfer::~FileClipboardTransfer() { cancel_receive(); }
void FileClipboardTransfer::cancel_receive() {
    target_.close(); target_.clear();
    if (!partial_.empty()) {
        std::error_code ec; std::filesystem::remove_all(partial_.parent_path(), ec); partial_.clear();
        log_file_clipboard(log_, "rx_discarded", {.id = receive_id_, .size = receive_size_, .offset = receive_offset_}, ec.value());
    }
    receive_id_ = 0;
}
void FileClipboardTransfer::cancel_send() {
    if (source_.is_open() || begin_pending_) {
        cancel_pending_ = true;
        log_file_clipboard(log_, "tx_cancel_requested", {.id = send_id_, .size = send_size_, .offset = send_offset_});
    }
    source_.close(); source_.clear(); begin_pending_ = false;
}
void FileClipboardTransfer::offer(const std::filesystem::path& path) {
    cancel_send();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    const auto u8 = path.filename().u8string();
    const std::string name(reinterpret_cast<const char*>(u8.data()), u8.size());
    if (ec || !std::filesystem::is_regular_file(path, ec) || size > kMaxClipboardFileSize || !safe_clipboard_filename(name)) {
        log_file_clipboard(log_, "source_rejected", {.size = ec ? 0 : size}, ec.value()); return;
    }
    errno = 0;
    source_.open(path, std::ios::binary);
    if (!source_) {
        const int error = errno; source_.clear();
        log_file_clipboard(log_, "source_open_failed", {.size = size}, error); return;
    }
    name_ = name; send_size_ = size; send_offset_ = 0;
    ++send_id_; if (!send_id_) ++send_id_;
    begin_pending_ = true;
    log_file_clipboard(log_, "tx_offer", {.id = send_id_, .size = send_size_});
}
bool FileClipboardTransfer::pump(const std::function<bool(std::span<const std::uint8_t>)>& send, std::size_t buffered) {
    if (buffered > kClipboardFileQueueLimit - kClipboardFileChunk - sizeof(FileClipboardHeader)) return true;
    FileClipboardHeader h; h.id = send_id_; h.size = send_size_; h.offset = send_offset_;
    const auto send_logged = [&](const char* stage, std::span<const std::uint8_t> payload = {}) {
        const bool ok = send(make_file_clipboard_message(h, payload));
        if (!ok || stage) log_file_clipboard(log_, ok ? stage : "tx_queue_failed", h);
        return ok;
    };
    if (cancel_pending_) { h.kind = 4; cancel_pending_ = false; return send_logged("tx_cancel_queued"); }
    if (!source_.is_open()) return true;
    if (begin_pending_) {
        h.kind = 1; begin_pending_ = false;
        return send_logged("tx_begin_queued", {reinterpret_cast<const std::uint8_t*>(name_.data()), name_.size()});
    }
    if (send_offset_ == send_size_) {
        h.kind = 3; source_.close(); return send_logged("tx_end_queued");
    }
    std::vector<std::uint8_t> chunk(static_cast<std::size_t>(std::min<std::uint64_t>(kClipboardFileChunk, send_size_ - send_offset_)));
    source_.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    if (source_.gcount() != static_cast<std::streamsize>(chunk.size())) {
        log_file_clipboard(log_, "source_read_failed", h); cancel_send(); return true;
    }
    h.kind = 2; send_offset_ += chunk.size();
    return send_logged(nullptr, chunk);
}
bool FileClipboardTransfer::pump_batch(
    const std::function<bool(std::span<const std::uint8_t>)>& send,
    const std::function<std::size_t()>& buffered) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
    for (int i = 0; i < 32 && sending(); ++i) {
        const auto queued = buffered();
        if (queued > kClipboardFileQueueLimit - kClipboardFileChunk - sizeof(FileClipboardHeader)) break;
        if (!pump(send, queued)) return false;
        if (std::chrono::steady_clock::now() >= deadline) break;
    }
    return true;
}
std::optional<std::filesystem::path> FileClipboardTransfer::receive(std::span<const std::uint8_t> bytes) {
    FileClipboardHeader h;
    struct Failure { const char* stage; unsigned long error = 0; };
    try {
        if (bytes.size() < sizeof(h)) throw Failure{"rx_truncated_header"};
        std::memcpy(&h, bytes.data(), sizeof(h));
        if (h.magic != kFileClipboardMagic || h.version != 1 || h.header_size != sizeof(h) ||
            !h.id || h.size > kMaxClipboardFileSize || h.offset > h.size ||
            h.payload_size > kClipboardFileChunk || bytes.size() != sizeof(h) + h.payload_size) throw Failure{"rx_invalid_header"};
        const auto payload = bytes.subspan(sizeof(h));
        if (h.kind == 5 || h.kind == 6) {
            log_file_clipboard(log_, h.kind == 5 ? "tx_peer_published" : "tx_peer_rejected", h); return {};
        }
        if (h.kind == 4) {
            if (!payload.empty()) throw Failure{"rx_invalid_cancel"};
            log_file_clipboard(log_, "rx_cancel", h); cancel_receive(); return {};
        }
        if (h.kind == 1) {
            log_file_clipboard(log_, "rx_begin", h);
            cancel_receive();
            const std::string name(reinterpret_cast<const char*>(payload.data()), payload.size());
            if (h.offset || !safe_clipboard_filename(name) || received_files_ >= kMaxClipboardSessionFiles ||
                received_bytes_ + h.size > kMaxClipboardSessionBytes) throw Failure{"rx_name_or_quota_rejected"};
            // GetTempFileName creates a unique entry, then reserve a private transfer directory.
            wchar_t temp[MAX_PATH], unique[MAX_PATH];
            if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"rmf", 0, unique)) throw Failure{"rx_temp_path_failed", GetLastError()};
            DeleteFileW(unique);
            if (!create_cache_directory(unique)) throw Failure{"rx_cache_directory_failed"};
            partial_ = std::filesystem::path(unique) / wide_name(name);
            target_.open(partial_, std::ios::binary | std::ios::trunc);
            if (!target_) throw Failure{"rx_cache_open_failed", static_cast<unsigned long>(errno)};
            receive_id_ = h.id; receive_size_ = h.size; receive_offset_ = 0;
            received_bytes_ += h.size; ++received_files_;
            return {};
        }
        if (!target_.is_open() || h.id != receive_id_ || h.size != receive_size_ || h.offset != receive_offset_) throw Failure{"rx_out_of_order"};
        if (h.kind == 2) {
            if (payload.empty() || payload.size() > h.size - h.offset) throw Failure{"rx_invalid_chunk"};
            target_.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
            if (!target_) throw Failure{"rx_cache_write_failed"};
            receive_offset_ += payload.size(); return {};
        }
        if (h.kind == 3) log_file_clipboard(log_, "rx_end", h);
        if (h.kind != 3 || !payload.empty() || h.offset != h.size) throw Failure{"rx_incomplete"};
        target_.flush(); if (!target_) throw Failure{"rx_cache_flush_failed"};
        target_.close();
        auto result = partial_; partial_.clear(); receive_id_ = 0;
        log_file_clipboard(log_, "rx_saved", h);
        return result;
    } catch (const Failure& failure) {
        log_file_clipboard(log_, failure.stage, h, failure.error);
    } catch (const std::exception&) {
        // Exception strings from OS/filesystem APIs can contain private paths.
        log_file_clipboard(log_, "rx_internal_failure", h);
    }
    cancel_receive();
    return {};
}
} // namespace remoe
