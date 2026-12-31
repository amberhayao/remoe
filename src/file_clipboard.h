#pragma once
#include <Windows.h>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {
constexpr std::uint32_t kFileClipboardMagic = 0x504C4346; // FCLP, little endian
constexpr std::uint64_t kMaxClipboardFileSize = 64ull * 1024 * 1024;
constexpr std::size_t kClipboardFileChunk = 16 * 1024;
constexpr std::size_t kClipboardFileQueueLimit = 256 * 1024;
constexpr auto kClipboardFileActivePoll = std::chrono::milliseconds(2);
constexpr auto kClipboardFileIdlePoll = std::chrono::milliseconds(20);
#pragma pack(push, 1)
struct FileClipboardHeader {
    std::uint32_t magic = kFileClipboardMagic;
    std::uint16_t version = 1, header_size = sizeof(FileClipboardHeader);
    std::uint32_t kind = 0, id = 0; // 1 begin(name), 2 data, 3 end, 4 cancel
    std::uint64_t size = 0, offset = 0;
    std::uint32_t payload_size = 0;
};
#pragma pack(pop)
static_assert(sizeof(FileClipboardHeader) == 36);
bool safe_clipboard_filename(std::string_view name);
std::vector<std::uint8_t> make_file_clipboard_message(FileClipboardHeader header,
    std::span<const std::uint8_t> payload = {});
// Keep diagnostics metadata-only: stage is a fixed label, never a path or payload.
using FileClipboardLog = std::function<void(std::string_view)>;
void log_file_clipboard(const FileClipboardLog& log, const char* stage,
                        FileClipboardHeader header = {}, unsigned long error = 0) noexcept;
// If requested, sample the sequence while the clipboard is still open, after any delayed rendering.
std::optional<std::filesystem::path> read_clipboard_file(const FileClipboardLog& log = {},
                                                        DWORD* captured_sequence = nullptr);
bool write_clipboard_file(const std::filesystem::path& path, const FileClipboardLog& log = {},
                          FileClipboardHeader header = {}, HWND owner = nullptr);
bool clipboard_has_files();

// Use only with a completed FileClipboardTransfer::receive path, never with a user-selected file.
struct PendingClipboardFile {
    const std::filesystem::path& path;
    bool published = false;
    ~PendingClipboardFile() noexcept {
        if (published) return;
        DeleteFileW(path.c_str());
        try { RemoveDirectoryW(path.parent_path().c_str()); } catch (...) {}
    }
};

// Call on one serialized clipboard thread (including receive). Disk usage is
// bounded to 256 MiB/session; completed cache files survive disconnect for paste.
class FileClipboardTransfer {
public:
    explicit FileClipboardTransfer(FileClipboardLog log = {});
    ~FileClipboardTransfer();
    void offer(const std::filesystem::path& path);
    void cancel_send();
    void cancel_receive();
    bool pump(const std::function<bool(std::span<const std::uint8_t>)>& send,
              std::size_t buffered);
    bool sending() const { return source_.is_open() || cancel_pending_; }
    // Bounded bursts keep the reliable queue fed without occupying the desktop
    // thread for an entire file. Re-check actual backpressure before each chunk.
    bool pump_batch(const std::function<bool(std::span<const std::uint8_t>)>& send,
                    const std::function<std::size_t()>& buffered);
    std::optional<std::filesystem::path> receive(std::span<const std::uint8_t> message);
private:
    FileClipboardLog log_;
    std::ifstream source_;
    std::ofstream target_;
    std::filesystem::path partial_;
    std::string name_;
    std::uint32_t send_id_ = 0, receive_id_ = 0, received_files_ = 0;
    std::uint64_t send_size_ = 0, send_offset_ = 0;
    std::uint64_t receive_size_ = 0, receive_offset_ = 0, received_bytes_ = 0;
    bool begin_pending_ = false, cancel_pending_ = false;
};
} // namespace remoe
