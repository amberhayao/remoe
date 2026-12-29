#pragma once

#include "file_clipboard.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

namespace remoe {

enum class HostFileClipboardMode { Disabled, ConfirmEach, Automatic, ConfirmIntoInbox };

constexpr bool confirms_files(HostFileClipboardMode mode) noexcept {
    return mode == HostFileClipboardMode::ConfirmEach || mode == HostFileClipboardMode::ConfirmIntoInbox;
}

// One object per foreground control connection. Network callbacks only pass
// owned packets into a bounded inbox. All local UI and file I/O run on run().
class ConfirmedFileClipboard {
public:
    using Packet = std::vector<std::uint8_t>;
    struct Callbacks {
        std::function<bool()> connected;
        std::function<bool(std::span<const std::uint8_t>)> send;
        std::function<std::size_t()> buffered;
        std::function<bool(const std::filesystem::path&, FileClipboardHeader, DWORD)> publish;
    };

    void enqueue(Packet packet) noexcept;
    void disconnect() noexcept { closed_ = true; }
    void run(std::stop_token stop, HostFileClipboardMode mode, const Callbacks& callbacks,
        const FileClipboardLog& log) noexcept;

private:
    friend class ConfirmedFileWorker;
    std::atomic_bool closed_{false};
    std::mutex mutex_;
    std::deque<Packet> packets_;
};

} // namespace remoe
