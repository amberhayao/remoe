#include "native_file_session.h"

#include "file_download.h"
#include "input_desktop_thread.h"
#include "file_clipboard.h"
#include "user_file_clipboard.h"
#include "webrtc_transport.h"
#include "windows_service.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

namespace remoe {
namespace {

using namespace std::chrono_literals;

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

void file_log(std::string_view line) {
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[%lld] %.*s\n", static_cast<long long>(now_ms),
                 static_cast<int>(line.size()), line.data());
}

} // namespace

struct NativeFileSession::Impl {
    explicit Impl(WebRtcTransport& channel) : transport(channel) {}

    ~Impl() {
        running = false;
        download_worker.request_stop();
        clipboard_worker.request_stop();
        if (download_worker.joinable()) download_worker.join();
        if (clipboard_worker.joinable()) clipboard_worker.join();
    }

    bool connected() const noexcept { return running.load() && transport.is_open(); }

    void start() {
        // Picking and opening a file as the logged-in user must not block clipboard IO.
        download_worker = std::jthread([this](std::stop_token stop) {
            try {
                DWORD session = 0;
                ProcessIdToSessionId(GetCurrentProcessId(), &session);
                const auto pick = [&](download::Source& source, const auto& active) {
                    auto file = user_file_clipboard::capture(session, 0, file_log, active,
                                                            is_running_as_local_system());
                    if (file && active()) user_file_clipboard::offer_as_user(source, *file, file_log);
                };
                const auto available = [&] { return !stop.stop_requested() && connected(); };
                while (available()) {
                    download_host.serve(pick, [&](auto packet) {
                        return available() && transport.send_binary(packet);
                    }, [&] { return transport.buffered_amount(); }, [&] {
                        return available() && user_file_clipboard::on_default_desktop();
                    });
                    std::this_thread::sleep_for(25ms);
                }
            } catch (const std::exception& error) {
                std::fprintf(stderr, "File download worker failed: %s\n", error.what());
                running = false;
            }
        });
        clipboard_worker = std::jthread([this](std::stop_token stop) { monitor(stop); });
    }

    void receive(std::span<const std::uint8_t> message) {
        if (!connected() || message.size() < sizeof(FileClipboardHeader)) return;
        FileClipboardHeader header;
        std::memcpy(&header, message.data(), sizeof(header));
        if (header.magic != kFileClipboardMagic) return;
        if (header.kind >= download::Request) {
            download_host.control(header, message.size());
            return;
        }
        try {
            input.run([&](InputDesktopThread::State desktop) {
                if (!connected()) return;
                if (!desktop.available || !desktop.default_desktop) {
                    transfer.cancel_receive();
                    return;
                }
                if (header.kind == 1) receive_sequence = GetClipboardSequenceNumber();
                bool accepted = false;
                if (auto path = transfer.receive(message)) {
                    PendingClipboardFile cache{*path};
                    if (receive_sequence != GetClipboardSequenceNumber()) {
                        log_file_clipboard(file_log, "publish_skipped_sequence_changed", header);
                    } else {
                        updates.start(file_log);
                        accepted = write_clipboard_file(*path, file_log, header, updates.window());
                    }
                    if (accepted) {
                        cache.published = true;
                        clipboard_sequence = GetClipboardSequenceNumber();
                        published_sequence = clipboard_sequence;
                    }
                }
                if (header.kind == 3) {
                    header.kind = accepted ? 5 : 6;
                    header.payload_size = 0;
                    if (connected()) (void)transport.send_binary(make_file_clipboard_message(header));
                }
            });
        } catch (const std::exception& error) {
            std::fprintf(stderr, "File clipboard receive failed: %s\n", error.what());
            running = false;
        }
    }

    void monitor(std::stop_token stop) {
        bool first_poll = true;
        bool desktop_skipped = false;
        auto last_probe = std::chrono::steady_clock::time_point::min();
        std::optional<bool> last_file_format;
        HWND last_owner = nullptr;
        const UINT virtual_format = RegisterClipboardFormatW(L"FileGroupDescriptorW");
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        const bool service = is_running_as_local_system();
        const bool user_reader = service || user_file_clipboard::needs_user_reader();
        std::optional<DWORD> last_user_probe;
        log_file_clipboard(file_log, "monitor_started");
        try {
            while (!stop.stop_requested() && connected()) {
                bool sending = false;
                std::optional<std::pair<DWORD, unsigned long long>> user_probe;
                input.run([&](InputDesktopThread::State desktop) {
                    if (!connected()) return;
                    if (!desktop.available || !desktop.default_desktop) {
                        if (!desktop_skipped) log_file_clipboard(file_log, desktop.available ?
                            "scan_nondefault_desktop" : "scan_desktop_unavailable");
                        desktop_skipped = true;
                        transfer.cancel_send();
                        transfer.cancel_receive();
                        return;
                    }
                    const DWORD current = GetClipboardSequenceNumber();
                    const DWORD previous = std::exchange(clipboard_sequence, current);
                    const bool changed = first_poll || current != previous;
                    bool send_file = false;
                    const auto now = std::chrono::steady_clock::now();
                    updates.start(file_log);
                    // Delayed Explorer rendering may not update the sequence until CF_HDROP is read.
                    const bool notified = updates.take_update();
                    if (changed || notified || desktop_skipped || now >= last_probe + 250ms) {
                        last_probe = now;
                        const bool has_files = clipboard_has_files();
                        const HWND owner = GetClipboardOwner();
                        const bool format_changed = last_file_format != has_files;
                        const bool owner_changed = last_file_format.has_value() && owner && owner != last_owner;
                        // A previous session may have published this same CF_HDROP before
                        // its hidden owner window was destroyed. Never echo it to a new peer.
                        const bool from_peer = (owner && owner == updates.window()) ||
                            (current != 0 && published_sequence.load() == current);
                        if (changed || notified || desktop_skipped || format_changed || owner_changed) {
                            DWORD owner_pid = 0, owner_session = 0;
                            if (owner) GetWindowThreadProcessId(owner, &owner_pid);
                            const bool owner_session_known = owner_pid && ProcessIdToSessionId(owner_pid, &owner_session);
                            const bool has_text = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
                            if (!from_peer && (changed || notified || format_changed || owner_changed)) {
                                if (!user_reader) {
                                    send_file = has_files;
                                } else if (owner_session_known && owner_session == session &&
                                           owner_pid != GetCurrentProcessId() && (has_files || !has_text) &&
                                           last_user_probe != current) {
                                    last_user_probe = current;
                                    user_probe.emplace(current, desktop.generation);
                                }
                            }
                            char line[256];
                            const int n = std::snprintf(line, sizeof(line),
                                "File clipboard: scan_default reason=%s seq=%lu previous=%lu hdrop=%d text=%d virtual=%d owner=%d owner_session_known=%d owner_session=%lu worker_session=%lu",
                                first_poll ? "initial" : desktop_skipped ? "desktop_resume" :
                                changed ? "sequence" : notified ? "notification" : owner_changed ? "owner" : "format_only",
                                current, previous, static_cast<int>(has_files), static_cast<int>(has_text),
                                static_cast<int>(virtual_format && IsClipboardFormatAvailable(virtual_format)),
                                static_cast<int>(owner != nullptr), static_cast<int>(owner_session_known),
                                owner_session, session);
                            if (n > 0 && static_cast<std::size_t>(n) < sizeof(line))
                                file_log({line, static_cast<std::size_t>(n)});
                        }
                        last_file_format = has_files;
                        last_owner = owner;
                    }
                    desktop_skipped = false;
                    first_poll = false;
                    if (changed || send_file) transfer.cancel_send();
                    if (send_file) {
                        DWORD captured = current;
                        const auto source = read_clipboard_file(file_log, &captured);
                        clipboard_sequence = captured;
                        if (source) transfer.offer(*source);
                    }
                    if (!transfer.pump_batch([&](auto packet) {
                        return connected() && transport.send_binary(packet);
                    }, [&] { return transport.buffered_amount(); })) running = false;
                    sending = transfer.sending();
                });
                if (user_probe && !stop.stop_requested() && connected()) {
                    // Do not block the clipboard thread on Explorer delayed rendering.
                    if (auto file = user_file_clipboard::capture(session, user_probe->first, file_log, {}, service)) {
                        input.run([&](InputDesktopThread::State desktop) {
                            if (!desktop.available || !desktop.default_desktop ||
                                desktop.generation != user_probe->second || !connected() ||
                                GetClipboardSequenceNumber() != file->sequence) return;
                            clipboard_sequence = file->sequence;
                            last_user_probe = file->sequence;
                            transfer.cancel_send();
                            user_file_clipboard::offer_as_user(transfer, *file, file_log);
                        });
                    }
                }
                std::this_thread::sleep_for(sending ? kClipboardFileActivePoll : kClipboardFileIdlePoll);
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "File clipboard worker failed: %s\n", error.what());
            running = false;
        }
        log_file_clipboard(file_log, "monitor_stopped");
    }

    WebRtcTransport& transport;
    std::atomic_bool running{true};
    FileClipboardTransfer transfer{file_log};
    download::Host download_host;
    DWORD clipboard_sequence = GetClipboardSequenceNumber(); // Only the desktop thread updates these.
    DWORD receive_sequence = 0;
    inline static std::atomic<DWORD> published_sequence{0};
    FileClipboardUpdateWindow updates;
    InputDesktopThread input{[this] { updates.stop(); }, {},
                             InputDesktopThread::kCaptureAccess | DESKTOP_CREATEWINDOW, "file clipboard"};
    std::jthread download_worker;
    std::jthread clipboard_worker;
};

NativeFileSession::NativeFileSession() = default;
NativeFileSession::~NativeFileSession() { stop(); }

void NativeFileSession::start(WebRtcTransport& transport) {
    std::lock_guard lock(mutex_);
    if (impl_) return;
    auto next = std::make_unique<Impl>(transport);
    next->start();
    impl_ = std::move(next);
}

void NativeFileSession::receive(std::span<const std::uint8_t> message) {
    std::lock_guard lock(mutex_);
    if (impl_) impl_->receive(message);
}

void NativeFileSession::stop() {
    std::unique_ptr<Impl> previous;
    {
        std::lock_guard lock(mutex_);
        if (impl_) impl_->running = false;
        previous = std::move(impl_);
    }
    // Join without holding the callback lock; subsequent receives are harmless.
    previous.reset();
}

} // namespace remoe
