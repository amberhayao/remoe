#include "confirmed_file_clipboard.h"
#include "confirmed_file_inbox.h"

#include <cfgmgr32.h>
#include <setupapi.h>
#include <shlobj.h>

#include <memory>
#include <utility>

namespace remoe {
namespace {
using confirmed_file::Clock;
using confirmed_file::ReceivePrompt;
constexpr wchar_t kWindowClass[] = L"RemoeConfirmedFileClipboard";
constexpr std::size_t kMaxQueuedPackets = 128;

bool desktop_named(HANDLE handle, const wchar_t* expected) noexcept {
    wchar_t name[64]{};
    return GetUserObjectInformationW(handle, UOI_NAME, name, sizeof(name), nullptr) &&
        CompareStringOrdinal(name, -1, expected, -1, TRUE) == CSTR_EQUAL;
}

bool local_desktop() noexcept {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !session ||
        session != WTSGetActiveConsoleSessionId() || !desktop_named(GetProcessWindowStation(), L"WinSta0") ||
        !desktop_named(GetThreadDesktop(GetCurrentThreadId()), L"Default")) return false;
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    const bool ordinary = desktop_named(input, L"Default");
    CloseDesktop(input);
    return ordinary;
}

// SendInput has no physical device. Exclude root/software/RDP keyboards,
// including remoe virtual input, rather than accepting ordinary key messages.
bool local_keyboard(HANDLE device) {
    if (!device) return false;
    constexpr UINT failed = static_cast<UINT>(-1);
    UINT chars = 0;
    if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, nullptr, &chars) == failed || !chars || chars > 2048) return false;
    std::wstring path(chars + 1, L'\0');
    if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, path.data(), &chars) == failed) return false;
    const auto devices = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (devices == INVALID_HANDLE_VALUE) return false;
    struct Guard { HDEVINFO value; ~Guard() { SetupDiDestroyDeviceInfoList(value); } } guard{devices};
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof(iface);
    if (!SetupDiOpenDeviceInterfaceW(devices, path.c_str(), 0, &iface)) return false;
    DWORD required = 0;
    (void)SetupDiGetDeviceInterfaceDetailW(devices, &iface, nullptr, 0, &required, nullptr);
    if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || required > 8192) return false;
    std::vector<std::uint8_t> bytes(required);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(bytes.data());
    detail->cbSize = sizeof(*detail);
    SP_DEVINFO_DATA info{};
    info.cbSize = sizeof(info);
    if (!SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, required, nullptr, &info)) return false;
    auto node = info.DevInst;
    for (unsigned depth = 0; depth < 16; ++depth) {
        wchar_t id[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return false;
        const std::wstring_view value(id);
        const auto begins = [value](std::wstring_view prefix) {
            const auto length = static_cast<int>(prefix.size());
            return value.size() >= prefix.size() &&
                CompareStringOrdinal(value.data(), length, prefix.data(), length, TRUE) == CSTR_EQUAL;
        };
        if (begins(L"ROOT\\") || begins(L"SWD\\") || begins(L"RDP\\")) return false;
        if (begins(L"USB\\VID_") || begins(L"ACPI\\PNP0303\\") || begins(L"ACPI\\PNP030B\\")) return true;
        DEVINST parent = 0;
        if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS || parent == node) return false;
        node = parent;
    }
    return false;
}

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
Handle handle(HANDLE h) { return {h == INVALID_HANDLE_VALUE ? nullptr : h, CloseHandle}; }

bool equal_path(std::wstring_view a, std::wstring_view b) noexcept {
    return a.size() == b.size() && CompareStringOrdinal(a.data(), static_cast<int>(a.size()),
        b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring local_app_data() {
    wchar_t* raw = nullptr;
    const auto result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
    return SUCCEEDED(result) && path ? path.get() : L"";
}

struct Outbox {
    std::wstring path;
    std::vector<Handle> directories;
};

// Pin every ancestor while the source is selected/sent. Reject aliases,
// redirected directories, and remote drives instead of following them.
std::optional<Outbox> open_outbox() {
    const auto base = local_app_data();
    if (base.size() < 4 || base.size() > 32000 || base[1] != L':' || base[2] != L'\\' ||
        base.find_first_of(L"/:", 2) != std::wstring::npos ||
        GetDriveTypeW(base.substr(0, 3).c_str()) != DRIVE_FIXED) return {};
    Outbox result{base + L"\\RemoeFileTransfer\\Outbox", {}};
    for (std::size_t start = 3; start < result.path.size();) {
        const auto end = result.path.find(L'\\', start);
        const auto part = std::wstring_view(result.path).substr(start, end == std::wstring::npos ? end : end - start);
        if (part.empty() || part.back() == L'.' || part.back() == L' ') return {};
        const auto path = L"\\\\?\\" + result.path.substr(0, end);
        if (start > base.size() && !CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
        auto dir = handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!dir || !GetFileInformationByHandle(dir.get(), &info) ||
            !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
        result.directories.push_back(std::move(dir));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return result;
}

struct Source {
    Outbox outbox;
    Handle file;
    std::filesystem::path path;
    std::wstring name;
    std::uint64_t size;
    DWORD sequence;
    Clock::time_point deadline;
};

std::optional<Source> stage_source(const FileClipboardLog& log) {
    DWORD sequence = 0;
    const auto copied = read_clipboard_file(log, &sequence);
    if (!copied) return {};
    auto box = open_outbox();
    if (!box) return {};
    std::wstring_view path = copied->native();
    if (path.starts_with(L"\\\\?\\")) path.remove_prefix(4);
    const auto sep = path.rfind(L'\\');
    if (sep == std::wstring_view::npos || !equal_path(path.substr(0, sep), box->path)) return {};
    const std::filesystem::path leaf(path.substr(sep + 1));
    const auto utf8 = leaf.u8string();
    if (!safe_clipboard_filename({reinterpret_cast<const char*>(utf8.data()), utf8.size()})) return {};
    auto full_path = std::filesystem::path(L"\\\\?\\" + box->path) / leaf;
    auto file = handle(CreateFileW(full_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    constexpr DWORD unsupported = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
        FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
        FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & unsupported) || info.nNumberOfLinks != 1) return {};
    const auto size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (size > kMaxClipboardFileSize) return {};
    return Source{std::move(*box), std::move(file), std::move(full_path), leaf.native(), size, sequence,
        Clock::now() + confirmed_file::kConfirmationTimeout};
}

std::wstring display_name(std::wstring name) {
    // Keep a peer-supplied label from reordering or breaking the prompt text.
    for (auto& ch : name) {
        if ((ch >= 0x200b && ch <= 0x200f) || (ch >= 0x2028 && ch <= 0x202e) ||
            (ch >= 0x2060 && ch <= 0x206f) || ch == 0xfeff) ch = L'?';
    }
    return name;
}

std::wstring display_name(std::string_view utf8) {
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) return L"?";
    std::wstring wide(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
        wide.data(), length)) return L"?";
    return display_name(std::move(wide));
}

} // namespace

class ConfirmedFileWorker {
public:
    ConfirmedFileWorker(ConfirmedFileClipboard& owner, std::stop_token stop,
        HostFileClipboardMode mode, const ConfirmedFileClipboard::Callbacks& cb, const FileClipboardLog& log)
        : owner_(owner), stop_(stop), mode_(mode), cb_(cb), log_(log), transfer_(log) {}

    ~ConfirmedFileWorker() {
        if (raw_registered_) {
            RAWINPUTDEVICE keyboard{1, 6, RIDEV_REMOVE, nullptr};
            (void)RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard));
        }
        if (window_) DestroyWindow(window_);
        if (owns_class_) UnregisterClassW(kWindowClass, GetModuleHandleW(nullptr));
    }

    void run() {
        if (!live() || !local_desktop() || !open()) return;
        (void)open_outbox();
        bool visible = false;
        while (live()) {
            if (local_desktop()) {
                poll();
                render();
                if (!visible) { ShowWindow(window_, SW_SHOWNOACTIVATE); visible = true; }
            } else {
                // Drop pending confirmation and file data on leaving the local desktop.
                (void)inbox_.reject();
                if (saved_) {
                    saved_.reset();
                    notice_ = L"File remains in the Inbox. The clipboard action was cleared.";
                }
                source_.reset();
                transfer_.cancel_receive();
                transfer_.cancel_send();
                armed_key_ = 0;
                {
                    std::lock_guard lock(owner_.mutex_);
                    owner_.packets_.clear();
                }
                if (visible) { ShowWindow(window_, SW_HIDE); visible = false; }
            }
            MSG msg{};
            for (unsigned i = 0; i < 32 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++i) {
                if (msg.message == WM_QUIT) return;
                DispatchMessageW(&msg);
            }
            const auto wait = transfer_.sending() ? kClipboardFileActivePoll : std::chrono::milliseconds(10);
            if (MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(wait.count()),
                QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) return;
        }
    }

private:
    bool live() const { return !stop_.stop_requested() && !owner_.closed_ && cb_.connected(); }
    bool can_transfer() const { return live() && local_desktop(); }
    bool can_confirm() const { return can_transfer() && GetForegroundWindow() == window_; }
    ReceivePrompt receive_prompt() const { return confirmed_file::receive_prompt(mode_, inbox_.pending(), saved_.has_value()); }

    bool open() {
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = wnd_proc;
        cls.lpszClassName = kWindowClass;
        cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
        cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        owns_class_ = RegisterClassW(&cls) != 0;
        if (!owns_class_ && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        window_ = CreateWindowExW(0, kWindowClass, L"remoe - File clipboard (local keyboard only)",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
            730, 260, nullptr, nullptr, cls.hInstance, this);
        if (!window_) return false;
        label_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            16, 16, 680, 195, window_, nullptr, cls.hInstance, nullptr);
        if (!label_) return false;
        RAWINPUTDEVICE keyboard{1, 6, 0, window_}; // Foreground only, no RIDEV_INPUTSINK.
        raw_registered_ = RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard)) != FALSE;
        return raw_registered_;
    }

    static LRESULT CALLBACK wnd_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<ConfirmedFileWorker*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        try {
            if (message == WM_INPUT) self->on_key(wparam, lparam);
            if (message == WM_KILLFOCUS || (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE))
                self->armed_key_ = 0;
            if (message == WM_CLOSE) { self->armed_key_ = 0; ShowWindow(window, SW_MINIMIZE); return 0; }
        } catch (...) { self->owner_.disconnect(); }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    void on_key(WPARAM wparam, LPARAM lparam) {
        if (GET_RAWINPUT_CODE_WPARAM(wparam) != RIM_INPUT || GetForegroundWindow() != window_ || !can_transfer()) return;
        RAWINPUT input{};
        UINT bytes = sizeof(input);
        const auto count = GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT,
            &input, &bytes, sizeof(RAWINPUTHEADER));
        if (count < offsetof(RAWINPUT, data.keyboard) + sizeof(RAWKEYBOARD) || count > sizeof(input) ||
            input.header.dwType != RIM_TYPEKEYBOARD) return;
        const auto key = input.data.keyboard.VKey;
        if (key != VK_F8 && key != VK_F9 && key != VK_F10) return;
        if (!(input.data.keyboard.Flags & RI_KEY_BREAK)) {
            if (!armed_key_ && local_keyboard(input.header.hDevice)) {
                armed_key_ = key;
                armed_device_ = input.header.hDevice;
                armed_revision_ = rendered_revision_;
            }
            return;
        }
        if (armed_key_ != key || armed_device_ != input.header.hDevice) return;
        armed_key_ = 0;
        // Process already queued cancels, desktop loss and timeouts before approval.
        poll();
        if (render() || !can_transfer() || GetForegroundWindow() != window_) return;
        act(key);
        render();
    }

    void result(FileClipboardHeader header, bool accepted) {
        if (!can_transfer() || cb_.buffered() > kClipboardFileQueueLimit) return;
        header.kind = accepted ? 5u : 6u;
        header.offset = header.size;
        (void)cb_.send(make_file_clipboard_message(header));
    }

    bool save_and_publish(const confirmed_file::PendingFile& item) {
        if (!can_transfer() || GetClipboardSequenceNumber() != item.sequence) return false;
        auto h = item.header;
        h.kind = 1; h.offset = 0;
        const auto name = std::span(reinterpret_cast<const std::uint8_t*>(item.name.data()), item.name.size());
        (void)transfer_.receive(make_file_clipboard_message(h, name));
        if (!transfer_.receiving()) return false;
        h.kind = 2;
        const auto data = std::span(item.data);
        while (h.offset < h.size && can_transfer()) {
            const auto n = (std::min)(kClipboardFileChunk, data.size() - static_cast<std::size_t>(h.offset));
            (void)transfer_.receive(make_file_clipboard_message(h, data.subspan(static_cast<std::size_t>(h.offset), n)));
            if (!transfer_.receiving()) return false;
            h.offset += n;
        }
        if (!can_transfer()) { transfer_.cancel_receive(); return false; }
        auto path = transfer_.receive(make_file_clipboard_message(item.header));
        return path && can_transfer() && cb_.publish(*path, item.header, item.sequence);
    }

    void save_in_inbox(const confirmed_file::PendingFile& item) {
        if (!inbox_quota_.allows(item.header.size)) {
            result(item.header, false);
            notice_ = L"Could not save the file: session Inbox quota reached.";
            return;
        }
        auto saved = confirmed_file::save_inbox_file(local_app_data(), item, [this] { return can_confirm(); });
        if (!saved) {
            result(item.header, false);
            notice_ = L"Could not save the file to the Inbox. Check its availability, name and free space.";
            return;
        }
        inbox_quota_.store(item.header.size);
        if (saved_) result(saved_->header, false); // Only the last saved item can be copied from this panel.
        saved_ = std::move(saved);
        // The existing FCLP success receipt means published, not merely saved.
        notice_ = L"File saved in the Inbox. Verify untrusted files before opening.";
    }

    void publish_from_inbox() {
        if (!saved_ || !can_confirm()) return;
        const auto sequence = GetClipboardSequenceNumber();
        const auto header = saved_->header;
        if (!confirmed_file::with_inbox_file(local_app_data(), *saved_, [&](const std::wstring& path) {
                return can_confirm() && cb_.publish(path, header, sequence);
            })) {
            notice_ = L"Could not copy the file. The saved file was not deleted.";
            return;
        }
        saved_.reset();
        result(header, true);
        notice_ = L"File copied to the Windows file clipboard. Verify it before opening.";
    }

    void act(USHORT key) {
        const auto now = Clock::now();
        if (key == VK_F10) {
            if (transfer_.sending()) transfer_.cancel_send();
            else if (source_) source_.reset();
            else if (const auto rejected = inbox_.reject()) result(*rejected, false);
            else if (saved_) {
                result(saved_->header, false);
                saved_.reset();
                notice_ = L"File remains in the Inbox. Copy to clipboard cancelled.";
                return;
            }
            notice_ = L"File operation cancelled.";
        } else if (key == VK_F8 && !transfer_.sending() && !inbox_.pending()) {
            source_ = stage_source(log_);
            notice_ = source_ ? L"" : L"Copy one ordinary file directly from the Outbox first.";
        } else if (key == VK_F9 && source_ && !transfer_.sending()) {
            if (now >= source_->deadline || GetClipboardSequenceNumber() != source_->sequence) {
                source_.reset();
                notice_ = L"Selection expired or clipboard changed. Inspect the file again.";
                return;
            }
            transfer_.offer(source_->path);
            notice_ = transfer_.sending() ? L"" : L"The selected file could not be opened.";
            if (!transfer_.sending()) source_.reset();
        } else if (key == VK_F9 && !transfer_.sending()) {
            const auto prompt = receive_prompt();
            if (prompt == ReceivePrompt::CopySaved) { publish_from_inbox(); return; }
            if (prompt != ReceivePrompt::ConfirmCopy && prompt != ReceivePrompt::ConfirmSave) return;
            if (auto item = inbox_.approve(armed_revision_, now)) {
                if (prompt == ReceivePrompt::ConfirmSave) { save_in_inbox(*item); return; }
                const bool accepted = save_and_publish(*item);
                result(item->header, accepted);
                notice_ = accepted ? L"File copied to the Windows file clipboard. Verify it before opening." :
                    L"Could not publish the file (clipboard changed, or transfer unavailable).";
            }
        }
    }

    void poll() {
        if (!can_transfer()) return;
        if (auto expired = inbox_.expire(Clock::now())) result(*expired, false);
        if (source_ && !transfer_.sending() && Clock::now() >= source_->deadline) {
            source_.reset();
            notice_ = L"The local selection expired.";
        }
        std::deque<ConfirmedFileClipboard::Packet> packets;
        {
            std::lock_guard lock(owner_.mutex_);
            packets.swap(owner_.packets_);
        }
        for (const auto& bytes : packets) {
            if (!can_transfer()) break;
            const auto frame = confirmed_file::decode(bytes);
            if (!frame) continue;
            const auto h = frame->header;
            if (h.kind == 5 || h.kind == 6) {
                (void)transfer_.receive(bytes);
                continue;
            }
            if (h.kind == 4 && frame->payload.empty() && saved_ && h.id == saved_->header.id && h.size == saved_->header.size) {
                saved_.reset();
                notice_ = L"File remains in the Inbox. The peer cancelled the clipboard action.";
            }
            const DWORD sequence = h.kind == 1 && mode_ == HostFileClipboardMode::ConfirmEach ? GetClipboardSequenceNumber() : 0;
            inbox_.ingest(*frame, sequence, Clock::now());
            if (h.kind == 3 && (!inbox_.pending() || !inbox_.pending()->complete ||
                h.id != inbox_.pending()->header.id || h.size != inbox_.pending()->header.size)) result(h, false);
        }
        if (transfer_.sending()) {
            if (!can_transfer()) return;
            if (!transfer_.pump_batch([&](auto bytes) { return can_transfer() && cb_.send(bytes); }, cb_.buffered))
                owner_.disconnect();
            if (!transfer_.sending()) {
                source_.reset();
                notice_ = L"File no longer sending. The peer controls its own acceptance.";
            }
        }
    }

    bool render() {
        std::wstring text = L"Focus this window and use a local USB or PS/2 keyboard.\r\n"
            L"Outbox: %LOCALAPPDATA%\\RemoeFileTransfer\\Outbox\r\n"
            L"F8: inspect the copied Outbox file.  F10: decline or cancel.\r\n\r\n";
        if (mode_ == HostFileClipboardMode::ConfirmIntoInbox) {
            text += L"Inbox: %LOCALAPPDATA%\\" + std::wstring(confirmed_file::kInboxRoot) + L"\\" +
                confirmed_file::kInboxName + L"\r\n\r\n";
        }
        if (transfer_.sending()) text += L"Sending the confirmed file...";
        else if (source_) text += L"F9: send this file to the connected peer:\r\n" + display_name(source_->name) +
            L" (" + std::to_wstring(source_->size) + L" bytes)";
        else if (const auto* pending = inbox_.pending()) {
            switch (receive_prompt()) {
            case ReceivePrompt::ConfirmCopy: text += L"F9: accept and replace the Windows file clipboard with:\r\n"; break;
            case ReceivePrompt::ConfirmSave: text += L"F9: save to the Inbox. Existing files are not overwritten:\r\n"; break;
            default: text += L"Waiting for the incoming file before asking for approval:\r\n"; break;
            }
            text += display_name(pending->name) + L" (" + std::to_wstring(pending->header.size) + L" bytes)";
        } else {
            text += notice_;
            if (receive_prompt() == ReceivePrompt::CopySaved)
                text += L"\r\nF9: replace the Windows file clipboard with this saved file (optional):\r\n" + display_name(saved_->name);
        }
        if (text == displayed_ && rendered_revision_ == inbox_.revision()) return false;
        // Key-down on one displayed item can never approve its replacement.
        armed_key_ = 0;
        rendered_revision_ = inbox_.revision();
        displayed_ = std::move(text);
        SetWindowTextW(label_, displayed_.c_str());
        return true;
    }

    ConfirmedFileClipboard& owner_;
    std::stop_token stop_;
    const HostFileClipboardMode mode_;
    const ConfirmedFileClipboard::Callbacks& cb_;
    const FileClipboardLog& log_;
    FileClipboardTransfer transfer_;
    confirmed_file::Inbox inbox_;
    confirmed_file::InboxQuota inbox_quota_;
    std::optional<confirmed_file::SavedInboxFile> saved_;
    std::optional<Source> source_;
    HWND window_ = nullptr, label_ = nullptr;
    bool owns_class_ = false, raw_registered_ = false;
    USHORT armed_key_ = 0;
    HANDLE armed_device_ = nullptr;
    std::uint64_t armed_revision_ = 0, rendered_revision_ = 0;
    std::wstring notice_, displayed_;
};

void ConfirmedFileClipboard::enqueue(Packet packet) noexcept {
    // Native downloads share FCLP framing, not the local approval queue or its capacity.
    if (closed_ || !confirmed_file::decode(packet)) return;
    try {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        if (packets_.size() >= kMaxQueuedPackets) {
            disconnect();
            packets_.clear();
        } else {
            packets_.push_back(std::move(packet));
        }
    } catch (...) { disconnect(); }
}

void ConfirmedFileClipboard::run(std::stop_token stop, HostFileClipboardMode mode, const Callbacks& cb,
    const FileClipboardLog& log) noexcept {
    try {
        if (!confirms_files(mode)) return;
        ConfirmedFileWorker worker(*this, stop, mode, cb, log);
        worker.run();
    } catch (...) {
        log_file_clipboard(log, "confirmed_worker_failed");
    }
    disconnect();
}

} // namespace remoe
