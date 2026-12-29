#include "host_clipboard_history.h"

#include "clipboard.h"
#include "file_clipboard.h"
#include "input_desktop_thread.h"

#include <Windows.h>
#include <ShlObj.h>
#include <wincrypt.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <utility>

namespace remoe {
namespace {

using namespace std::chrono_literals;
constexpr auto kMaxProtectedSize = kClipboardHistoryMaxPayload + 64 * 1024;

struct ProtectedBuffer {
    DATA_BLOB blob{};
    ~ProtectedBuffer() {
        if (!blob.pbData) return;
        SecureZeroMemory(blob.pbData, blob.cbData);
        LocalFree(blob.pbData);
    }
};

ClipboardHistory load_history(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(kMaxProtectedSize)) return {};
    input.seekg(0);
    std::vector<std::uint8_t> encrypted(static_cast<std::size_t>(size));
    if (!input.read(reinterpret_cast<char*>(encrypted.data()), static_cast<std::streamsize>(size))) return {};
    DATA_BLOB source{static_cast<DWORD>(encrypted.size()), encrypted.data()};
    ProtectedBuffer clear;
    if (!CryptUnprotectData(&source, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &clear.blob)) return {};
    return decode_clipboard_history_payload({clear.blob.pbData, clear.blob.cbData})
        .value_or(ClipboardHistory{});
}

bool save_history(const std::filesystem::path& path, std::span<std::uint8_t> bytes) {
    DATA_BLOB clear{static_cast<DWORD>(bytes.size()), bytes.data()};
    ProtectedBuffer encrypted;
    const BOOL encrypted_ok = CryptProtectData(&clear, L"remoe clipboard history", nullptr,
        nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &encrypted.blob);
    SecureZeroMemory(bytes.data(), bytes.size());
    if (!encrypted_ok) return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    bool written = false;
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(encrypted.blob.pbData), encrypted.blob.cbData);
        output.close();
        written = static_cast<bool>(output);
    }
    if (written && MoveFileExW(temporary.c_str(), path.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    std::filesystem::remove(temporary, error);
    return false;
}

} // namespace

std::unique_ptr<HostClipboardHistory> HostClipboardHistory::create() {
    PWSTR local_app_data = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data))) return nullptr;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> base(local_app_data, CoTaskMemFree);
    return std::unique_ptr<HostClipboardHistory>(new HostClipboardHistory(
        std::filesystem::path(base.get()) / L"remoe" / L"host-clipboard-history-v1.bin"));
}

HostClipboardHistory::HostClipboardHistory(std::filesystem::path path)
    : path_(std::move(path)), history_(load_history(path_)),
      worker_([this](std::stop_token stop) { poll(stop); }) {}

std::optional<std::vector<std::uint8_t>> HostClipboardHistory::snapshot_if_changed(
    std::optional<std::uint64_t>& revision) {
    std::lock_guard lock(mutex_);
    if (revision == history_.revision()) return std::nullopt;
    auto payload = encode_clipboard_history_payload(&history_);
    revision = history_.revision();
    return payload;
}

void HostClipboardHistory::poll(std::stop_token stop) {
    try {
        InputDesktopThread desktop({}, {}, InputDesktopThread::kCaptureAccess, "clipboard history");
        std::optional<DWORD> captured_sequence;
        unsigned read_attempts = 0;
        std::optional<DWORD> attempted_sequence;
        auto saved_revision = history_.revision();
        auto last_save = std::chrono::steady_clock::now();
        bool save_failed = false;
        const auto flush = [&] {
            auto revision = std::optional{saved_revision};
            if (auto bytes = snapshot_if_changed(revision)) {
                if (save_history(path_, *bytes)) {
                    saved_revision = *revision;
                    save_failed = false;
                } else if (!save_failed) {
                    std::fprintf(stderr, "Could not save Windows clipboard history\n");
                    save_failed = true;
                }
            }
        };
        while (!stop.stop_requested()) {
            // Only observe the current clipboard after a sequence change. Do not
            // read the login desktop, Windows history, or private formats.
            desktop.run([&](InputDesktopThread::State state) {
                if (!state.available || !state.default_desktop) return;
                const DWORD sequence = GetClipboardSequenceNumber();
                if (sequence == 0 || captured_sequence == sequence) return;
                if (attempted_sequence != sequence) {
                    attempted_sequence = sequence;
                    read_attempts = 0;
                }
                if (read_attempts >= 3) return;
                ++read_attempts;
                if (clipboard_has_files()) {
                    captured_sequence = sequence;
                    return;
                }
                const auto text = read_clipboard_text();
                if (!text || sequence != GetClipboardSequenceNumber()) return;
                captured_sequence = sequence;
                const auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                if (timestamp >= 0) {
                    std::lock_guard lock(mutex_);
                    history_.record(*text, static_cast<std::uint64_t>(timestamp));
                }
            });
            const auto now = std::chrono::steady_clock::now();
            if (now - last_save >= 2s) {
                last_save = now;
                flush();
            }
            std::this_thread::sleep_for(250ms);
        }
        flush();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Clipboard history worker failed: %s\n", error.what());
    }
}

} // namespace remoe
