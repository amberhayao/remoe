#include "file_clipboard.h"
#include <Windows.h>
#include <shellapi.h>
#include <shlobj_core.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <algorithm>
#include <cctype>
#include <iostream>
#include <stdexcept>

namespace remoe {
namespace {
bool open_files_clipboard(HWND owner = nullptr) {
    for (int i = 0; i < 5; ++i) { if (OpenClipboard(owner)) return true; Sleep(5); }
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
bool clipboard_has_files() { return IsClipboardFormatAvailable(CF_HDROP) != FALSE; }
std::optional<std::filesystem::path> read_clipboard_file() {
    if (!clipboard_has_files() || !open_files_clipboard()) return std::nullopt;
    const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    std::optional<std::filesystem::path> result;
    if (drop && DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) == 1) {
        const UINT n = DragQueryFileW(drop, 0, nullptr, 0);
        if (n && n < 32768) {
            std::wstring path(n + 1, L'\0');
            if (DragQueryFileW(drop, 0, path.data(), n + 1) == n) { path.resize(n); result = path; }
        }
    }
    CloseClipboard();
    return result;
}
bool write_clipboard_file(const std::filesystem::path& path) {
    const auto w = path.wstring();
    const auto bytes = sizeof(DROPFILES) + (w.size() + 2) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!data) return false;
    auto* drop = static_cast<DROPFILES*>(GlobalLock(data));
    if (!drop) { GlobalFree(data); return false; }
    drop->pFiles = sizeof(DROPFILES); drop->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(drop) + sizeof(DROPFILES), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(data);
    // A real owner is required: OpenClipboard(nullptr) followed by
    // EmptyClipboard leaves no owner and SetClipboardData fails.
    HWND owner = CreateWindowExW(0, L"STATIC", L"remoe-file-clipboard", 0,
                                 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!owner) { GlobalFree(data); return false; }
    if (!open_files_clipboard(owner)) { DestroyWindow(owner); GlobalFree(data); return false; }
    const bool ok = EmptyClipboard() && SetClipboardData(CF_HDROP, data);
    CloseClipboard();
    DestroyWindow(owner);
    if (!ok) GlobalFree(data);
    return ok;
}
std::vector<std::uint8_t> make_file_clipboard_message(FileClipboardHeader h, std::span<const std::uint8_t> payload) {
    h.payload_size = static_cast<std::uint32_t>(payload.size());
    std::vector<std::uint8_t> bytes(sizeof(h) + payload.size());
    std::memcpy(bytes.data(), &h, sizeof(h));
    if (!payload.empty()) std::memcpy(bytes.data() + sizeof(h), payload.data(), payload.size());
    return bytes;
}
FileClipboardTransfer::~FileClipboardTransfer() { cancel_receive(); }
void FileClipboardTransfer::cancel_receive() {
    target_.close(); target_.clear();
    if (!partial_.empty()) { std::error_code ec; std::filesystem::remove_all(partial_.parent_path(), ec); partial_.clear(); }
    receive_id_ = 0;
}
void FileClipboardTransfer::cancel_send() {
    if (source_.is_open() || begin_pending_) cancel_pending_ = true;
    source_.close(); source_.clear(); begin_pending_ = false;
}
void FileClipboardTransfer::offer(const std::filesystem::path& path) {
    cancel_send();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    const auto u8 = path.filename().u8string();
    const std::string name(reinterpret_cast<const char*>(u8.data()), u8.size());
    if (ec || !std::filesystem::is_regular_file(path, ec) || size > kMaxClipboardFileSize || !safe_clipboard_filename(name)) {
        std::cerr << "File clipboard: only one regular file up to 64 MiB with a safe name is supported\n"; return;
    }
    source_.open(path, std::ios::binary);
    if (!source_) { source_.clear(); return; }
    name_ = name; send_size_ = size; send_offset_ = 0;
    ++send_id_; if (!send_id_) ++send_id_;
    begin_pending_ = true;
}
bool FileClipboardTransfer::pump(const std::function<bool(std::span<const std::uint8_t>)>& send, std::size_t buffered) {
    if (buffered > kClipboardFileQueueLimit - kClipboardFileChunk - sizeof(FileClipboardHeader)) return true;
    FileClipboardHeader h; h.id = send_id_; h.size = send_size_; h.offset = send_offset_;
    if (cancel_pending_) { h.kind = 4; cancel_pending_ = false; return send(make_file_clipboard_message(h)); }
    if (!source_.is_open()) return true;
    if (begin_pending_) {
        h.kind = 1; begin_pending_ = false;
        return send(make_file_clipboard_message(h, {reinterpret_cast<const std::uint8_t*>(name_.data()), name_.size()}));
    }
    if (send_offset_ == send_size_) {
        h.kind = 3; source_.close(); return send(make_file_clipboard_message(h));
    }
    std::vector<std::uint8_t> chunk(static_cast<std::size_t>(std::min<std::uint64_t>(kClipboardFileChunk, send_size_ - send_offset_)));
    source_.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    if (source_.gcount() != static_cast<std::streamsize>(chunk.size())) { cancel_send(); return true; }
    h.kind = 2; send_offset_ += chunk.size();
    return send(make_file_clipboard_message(h, chunk));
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
    try {
        FileClipboardHeader h;
        if (bytes.size() < sizeof(h)) throw std::runtime_error("truncated header");
        std::memcpy(&h, bytes.data(), sizeof(h));
        if (h.magic != kFileClipboardMagic || h.version != 1 || h.header_size != sizeof(h) ||
            !h.id || h.size > kMaxClipboardFileSize || h.offset > h.size ||
            h.payload_size > kClipboardFileChunk || bytes.size() != sizeof(h) + h.payload_size) throw std::runtime_error("invalid header");
        const auto payload = bytes.subspan(sizeof(h));
        if (h.kind == 5 || h.kind == 6) return {};
        if (h.kind == 4) { if (!payload.empty()) throw std::runtime_error("invalid cancel"); cancel_receive(); return {}; }
        if (h.kind == 1) {
            cancel_receive();
            const std::string name(reinterpret_cast<const char*>(payload.data()), payload.size());
            if (h.offset || !safe_clipboard_filename(name) || received_files_ >= 256 || received_bytes_ + h.size > 256ull * 1024 * 1024) throw std::runtime_error("name or quota rejected");
            // GetTempFileName creates a unique entry, then reserve a private transfer directory.
            wchar_t temp[MAX_PATH], unique[MAX_PATH];
            if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"rmf", 0, unique)) throw std::runtime_error("temp path unavailable");
            DeleteFileW(unique);
            if (!create_cache_directory(unique)) throw std::runtime_error("temp directory unavailable");
            partial_ = std::filesystem::path(unique) / wide_name(name);
            target_.open(partial_, std::ios::binary | std::ios::trunc);
            if (!target_) throw std::runtime_error("cannot create cache file");
            receive_id_ = h.id; receive_size_ = h.size; receive_offset_ = 0;
            received_bytes_ += h.size; ++received_files_;
            return {};
        }
        if (!target_.is_open() || h.id != receive_id_ || h.size != receive_size_ || h.offset != receive_offset_) throw std::runtime_error("out of order transfer");
        if (h.kind == 2) {
            if (payload.empty() || payload.size() > h.size - h.offset) throw std::runtime_error("invalid chunk");
            target_.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
            if (!target_) throw std::runtime_error("cache write failed");
            receive_offset_ += payload.size(); return {};
        }
        if (h.kind != 3 || !payload.empty() || h.offset != h.size) throw std::runtime_error("incomplete file");
        target_.flush(); if (!target_) throw std::runtime_error("cache flush failed");
        target_.close();
        auto result = partial_; partial_.clear(); receive_id_ = 0;
        return result;
    } catch (const std::exception& e) { cancel_receive(); std::cerr << "File clipboard: " << e.what() << '\n'; return {}; }
}
} // namespace remoe
