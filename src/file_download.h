#pragma once
#include "file_clipboard.h"
#include <atomic>
#include <mutex>

namespace remoe::download {
// Extension of the reliable file framing. No source or destination paths on the wire.
// Clipboard kinds 1..6 retain their original limits and state machines.
enum Kind : std::uint32_t { Request = 8, Picking, Offer, Accept, Data, End, Cancel, Failed };
using Header = FileClipboardHeader;
using Clock = std::chrono::steady_clock;
using Send = std::function<bool(std::span<const std::uint8_t>)>;

class Source {
public:
    void offer(const std::filesystem::path& path);
private:
    friend class Host;
    std::ifstream file_;
    std::string name_;
    std::uint64_t size_ = 0;
};

class Host {
public:
    // Network callbacks only signal the worker. The picker, file and transport
    // operations all run outside the input thread.
    void control(Header h, std::size_t bytes);
    using Pick = std::function<void(Source&, const std::function<bool()>&)>;
    void serve(const Pick& pick, const Send& send, const std::function<std::size_t()>& buffered,
               const std::function<bool()>& available);
private:
    std::atomic_uint32_t request_{0}, accepted_{0}, cancelled_{0};
};

class Client {
public:
    ~Client();
    // Called from the window thread. Never hold the state lock over a modal dialog.
    using SaveAs = std::function<std::filesystem::path(const std::wstring&, std::uint64_t)>;
    std::wstring update(bool clicked, const SaveAs& choose);
    std::optional<Header> take_command();
    void receive(Header h, std::span<const std::uint8_t> payload);
    void disconnect();
private:
    enum class Phase { Idle, Waiting, Selecting, Offered, Saving, Receiving };
    void stop(const wchar_t* status, bool cancel);
    bool prepare(const std::filesystem::path& path);
    std::mutex mutex_;
    Phase phase_ = Phase::Idle;
    std::optional<Header> command_;
    std::uint32_t id_ = 0;
    std::uint64_t size_ = 0, offset_ = 0;
    Clock::time_point deadline_{};
    std::wstring name_, status_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::filesystem::path partial_, destination_;
};
} // namespace remoe::download
