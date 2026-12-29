#include "launcher_window.h"

#include "account_client.h"
#include "client_identity.h"
#include "direct_connection.h"
#include "resource.h"
#include "video_preferences_controls.h"

#include <windows.h>
#include <shellapi.h>

#include <chrono>
#include <cstdlib>
#include <future>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace remoe {
namespace {

constexpr int kServerEdit = 100;
constexpr int kLoginButton = 101;
constexpr int kHostList = 102;
constexpr int kRefreshButton = 103;
constexpr int kConnectButton = 104;
constexpr int kLogoutButton = 105;
constexpr int kFpsEdit = 106;
constexpr int kBitrateEdit = 107;
constexpr int kScaleEdit = 108;
constexpr int kStatusText = 109;
constexpr int kFixedQualityCheck = 110;
constexpr int kQualityEdit = 111;
constexpr int kDirectHost = 112;
constexpr int kDirectPort = 113;
constexpr int kDirectKey = 114;
constexpr int kDirectConnect = 115;
constexpr int kRememberDirect = 116;
constexpr int kForgetDirect = 117;
constexpr int kAudioBitrateEdit = 118;
constexpr int kWeakNetworkCheck = 119;
constexpr int kReceiveAudioCheck = 120;
constexpr int kClipboardFilesCheck = 121;
constexpr int kVideoCodecCombo = 122;

std::wstring widen(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return L"Invalid UTF-8";
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::string narrow(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw std::runtime_error("invalid window text");
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring control_text(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring result(static_cast<std::size_t>(length) + 1, L'\0');
    GetWindowTextW(control, result.data(), length + 1);
    result.resize(static_cast<std::size_t>(length));
    return result;
}

std::uint32_t control_u32(HWND control, std::uint32_t minimum, std::uint32_t maximum,
                          const char* name) {
    const std::string text = narrow(control_text(control));
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 10);
    if (!end || *end || value < minimum || value > maximum) {
        throw std::runtime_error(std::string(name) + " is out of range");
    }
    return static_cast<std::uint32_t>(value);
}

enum class TaskKind { None, Restore, StartAuthorization, PollAuthorization, RefreshHosts, Connect, Logout };

struct TaskResult {
    TaskKind kind = TaskKind::None;
    std::string error;
    std::optional<DeviceAuthorization> authorization;
    std::optional<NativeTokens> tokens;
    std::vector<AccountHost> hosts;
    std::string invite;
};

class LauncherWindow {
public:
    LauncherWindow(ClientVideoMode initial_mode,
                   ClientCodecPreference initial_codec,
                   std::function<void(const ClientOptions&)> start_session)
        : initial_mode_(initial_mode), initial_codec_(initial_codec), start_session_(std::move(start_session)) {}

    void show() {
        dpi_ = GetDpiForSystem();
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = window_proc;
        window_class.hInstance = GetModuleHandleW(nullptr);
        window_class.hIcon = LoadIconW(window_class.hInstance, MAKEINTRESOURCEW(IDI_REMOE_ICON));
        window_class.hIconSm = static_cast<HICON>(LoadImageW(
            window_class.hInstance, MAKEINTRESOURCEW(IDI_REMOE_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        window_class.lpszClassName = L"RemoeClientLauncher";
        if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            throw std::runtime_error("could not register the client launcher window");
        }
        constexpr DWORD window_style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT rectangle{0, 0, scale(620), scale(686)};
        AdjustWindowRectExForDpi(&rectangle, window_style, FALSE, 0, dpi_);
        window_ = CreateWindowExW(0, window_class.lpszClassName, L"remoe client", window_style,
                                  CW_USEDEFAULT, CW_USEDEFAULT,
                                  rectangle.right - rectangle.left, rectangle.bottom - rectangle.top,
                                  nullptr, nullptr,
                                  window_class.hInstance, this);
        if (!window_) {
            throw std::runtime_error("could not create the client launcher window (Win32 " +
                                     std::to_string(GetLastError()) + ")");
        }
        ShowWindow(window_, SW_SHOW);
        UpdateWindow(window_);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (task_.valid()) task_.wait();
        if (session_task_.valid()) session_task_.wait();
    }

private:
    int scale(int value) const noexcept {
        return MulDiv(value, static_cast<int>(dpi_), 96);
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<LauncherWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = static_cast<LauncherWindow*>(create->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return self ? self->handle_message(message, wparam, lparam)
                    : DefWindowProcW(window, message, wparam, lparam);
    }

    HWND add_control(const wchar_t* type, const wchar_t* text, DWORD style,
                     int x, int y, int width, int height, int id = 0) {
        HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style,
                                       scale(x), scale(y), scale(width), scale(height), window_,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        return control;
    }

    void create_font() {
        if (font_owned_ && font_) DeleteObject(font_);
        font_ = nullptr;
        font_owned_ = false;
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi_)) {
            font_ = CreateFontIndirectW(&metrics.lfMessageFont);
            font_owned_ = font_ != nullptr;
        }
        if (!font_) font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    }

    void create_controls() {
        create_font();
        add_control(L"STATIC", L"信令服务器", 0, 20, 20, 100, 24);
        server_ = add_control(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 125, 18, 350, 25, kServerEdit);
        login_ = add_control(L"BUTTON", L"使用 passkey 登录", BS_PUSHBUTTON, 485, 17, 110, 27, kLoginButton);
        add_control(L"STATIC", L"我的电脑", 0, 20, 65, 100, 22);
        hosts_list_ = add_control(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                                  20, 90, 575, 193, kHostList);
        weak_network_ = add_control(L"BUTTON", L"弱网模式（RTP + 自适应 CBR）", BS_AUTOCHECKBOX | WS_TABSTOP,
                                    20, 287, 285, 25, kWeakNetworkCheck);
        SendMessageW(weak_network_, BM_SETCHECK,
                     initial_mode_ == ClientVideoMode::WeakNetwork ? BST_CHECKED : BST_UNCHECKED, 0);
        add_control(L"STATIC", L"RTP 编码", 0, 320, 290, 75, 22);
        video_codec_ = add_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL,
                                   400, 287, 195, 160, kVideoCodecCombo);
        for (const auto* label : {L"自动（AV1 → H.265 → H.264）", L"优先 AV1",
                                  L"优先 H.265 (HEVC)", L"优先 H.264", L"原版 AV1（仅 AV1）"})
            SendMessageW(video_codec_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(video_codec_, CB_SETCURSEL, static_cast<WPARAM>(initial_codec_), 0);
        mode_hint_ = add_control(L"STATIC", L"", SS_LEFT, 20, 313, 575, 37);
        add_control(L"STATIC", L"FPS", 0, 20, 355, 35, 22);
        fps_ = add_control(L"EDIT", L"60", WS_BORDER | ES_NUMBER, 55, 352, 55, 25, kFpsEdit);
        bitrate_label_ = add_control(L"STATIC", L"网络 Mbps", 0, 130, 355, 75, 22);
        bitrate_ = add_control(L"EDIT", L"20", WS_BORDER | ES_NUMBER, 210, 352, 65, 25, kBitrateEdit);
        add_control(L"STATIC", L"缩放 %", 0, 295, 355, 55, 22);
        scale_ = add_control(L"EDIT", L"100", WS_BORDER | ES_NUMBER, 355, 352, 60, 25, kScaleEdit);
        fixed_quality_ = add_control(L"BUTTON", L"固定质量", BS_AUTOCHECKBOX,
                                     430, 352, 80, 25, kFixedQualityCheck);
        quality_ = add_control(L"EDIT", L"28", WS_BORDER | ES_NUMBER,
                               520, 352, 55, 25, kQualityEdit);
        refresh_ = add_control(L"BUTTON", L"刷新", BS_PUSHBUTTON, 20, 395, 80, 28, kRefreshButton);
        connect_ = add_control(L"BUTTON", L"连接", BS_DEFPUSHBUTTON, 110, 395, 100, 28, kConnectButton);
        logout_ = add_control(L"BUTTON", L"退出登录", BS_PUSHBUTTON, 220, 395, 90, 28, kLogoutButton);
        receive_audio_ = add_control(L"BUTTON", L"接收声音（仅本次）", BS_AUTOCHECKBOX | WS_TABSTOP,
                                     20, 434, 165, 25, kReceiveAudioCheck);
        add_control(L"STATIC", L"Opus kbps", 0, 195, 437, 85, 22);
        audio_bitrate_ = add_control(L"EDIT", L"96", WS_BORDER | ES_NUMBER,
                                     285, 434, 70, 25, kAudioBitrateEdit);
        clipboard_files_ = add_control(L"BUTTON", L"允许单文件收发（仅本次）", BS_AUTOCHECKBOX | WS_TABSTOP,
                                       370, 434, 225, 25, kClipboardFilesCheck);
        status_ = add_control(L"STATIC", L"请输入服务器地址并使用 passkey 登录。", SS_LEFT,
                              20, 476, 575, 40, kStatusText);
        add_control(L"STATIC", L"IP 直连（无需登录；双方使用相同的 64 位十六进制密钥）", 0, 20, 526, 575, 22);
        add_control(L"STATIC", L"IP/域名", 0, 20, 559, 65, 22);
        direct_host_ = add_control(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 90, 556, 275, 25, kDirectHost);
        add_control(L"STATIC", L"端口", 0, 385, 559, 40, 22);
        direct_port_ = add_control(L"EDIT", L"5000", WS_BORDER | ES_NUMBER, 435, 556, 75, 25, kDirectPort);
        add_control(L"STATIC", L"密钥", 0, 20, 599, 60, 22);
        direct_key_ = add_control(L"EDIT", L"", WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL, 90, 596, 355, 25, kDirectKey);
        SendMessageW(direct_key_, EM_SETLIMITTEXT, 64, 0);
        direct_connect_ = add_control(L"BUTTON", L"IP 直连", BS_PUSHBUTTON, 465, 594, 130, 28, kDirectConnect);
        remember_direct_ = add_control(L"BUTTON", L"记住地址和密钥（本机加密）", BS_AUTOCHECKBOX, 90, 639, 340, 25, kRememberDirect);
        SendMessageW(remember_direct_, BM_SETCHECK, BST_CHECKED, 0);
        forget_direct_ = add_control(L"BUTTON", L"忘记密钥", BS_PUSHBUTTON, 465, 636, 130, 28, kForgetDirect);
        const auto preferences = load_video_preferences();
        audio_bitrate_kbps_ = preferences.audio_bitrate_kbps;
        apply_video_preferences(video_controls(), preferences);
        update_controls();
        if (const auto identity = load_client_identity()) {
            identity_ = identity;
            SetWindowTextW(server_, widen(identity->server_origin).c_str());
            set_status("已加载账号配置；点刷新恢复登录，或直接使用下方 IP 直连。\nIP 直连不会自动访问账号服务器。");
            update_controls();
        }
        if (auto direct = load_direct_client_profile()) {
            SetWindowTextW(direct_host_, widen(direct->host).c_str());
            SetWindowTextW(direct_port_, std::to_wstring(direct->port).c_str());
            SetWindowTextW(direct_key_, widen(direct->key).c_str());
            SecureZeroMemory(direct->key.data(), direct->key.size());
            saved_direct_key_loaded_ = true;
            set_status("已安全填入上次直连地址和密钥，点击 IP 直连即可。密钥仅保存在本机当前 Windows 用户下。");
        }
    }

    VideoPreferenceControls video_controls() const noexcept {
        return {fps_, bitrate_, scale_, fixed_quality_, quality_, audio_bitrate_};
    }

    [[nodiscard]] bool receive_audio() const noexcept {
        return SendMessageW(receive_audio_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    }

    [[nodiscard]] VideoPreferences read_session_preferences() const {
        return read_video_preferences(video_controls(), receive_audio() ? 0 : audio_bitrate_kbps_);
    }

    void remember_video_settings(const VideoPreferences& settings) noexcept {
        audio_bitrate_kbps_ = settings.audio_bitrate_kbps;
        if (!save_video_preferences(settings)) {
            OutputDebugStringW(L"remoe: video settings could not be saved; current connection is unaffected.\n");
        }
    }

    [[nodiscard]] ClientVideoMode selected_video_mode() const noexcept {
        return SendMessageW(weak_network_, BM_GETCHECK, 0, 0) == BST_CHECKED
            ? ClientVideoMode::WeakNetwork : ClientVideoMode::LowLatency;
    }

    void read_session_options(ClientOptions& selection) {
        const auto preferences = read_session_preferences();
        selection.receive_audio = receive_audio();
        selection.clipboard_files = SendMessageW(clipboard_files_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        remember_video_settings(preferences);
        selection.video_mode = selected_video_mode();
        const auto codec = SendMessageW(video_codec_, CB_GETCURSEL, 0, 0);
        if (selection.video_mode == ClientVideoMode::WeakNetwork && codec != CB_ERR)
            selection.codec_preference = static_cast<ClientCodecPreference>(codec);
        static_cast<VideoPreferences&>(selection) = session_video_preferences(preferences, selection.video_mode);
    }

    void set_status(std::string_view value) { SetWindowTextW(status_, widen(value).c_str()); }

    void update_controls() {
        const BOOL idle = task_kind_ == TaskKind::None && !session_running_;
        EnableWindow(server_, idle && !identity_.has_value());
        EnableWindow(login_, idle && !identity_.has_value());
        EnableWindow(refresh_, idle && identity_.has_value());
        EnableWindow(logout_, idle && identity_.has_value());
        const int selected = static_cast<int>(SendMessageW(hosts_list_, LB_GETCURSEL, 0, 0));
        const bool host_online = selected >= 0 && static_cast<std::size_t>(selected) < hosts_.size() &&
                                 hosts_[static_cast<std::size_t>(selected)].online;
        EnableWindow(connect_, idle && identity_.has_value() && host_online);
        const bool fixed_quality =
            SendMessageW(fixed_quality_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        EnableWindow(direct_host_, idle);
        EnableWindow(direct_port_, idle);
        EnableWindow(direct_key_, idle);
        EnableWindow(direct_connect_, idle);
        EnableWindow(remember_direct_, idle);
        EnableWindow(forget_direct_, idle);
        EnableWindow(bitrate_, idle);
        EnableWindow(receive_audio_, idle);
        EnableWindow(audio_bitrate_, idle && receive_audio());
        EnableWindow(clipboard_files_, idle);
        const bool weak_network = selected_video_mode() == ClientVideoMode::WeakNetwork;
        EnableWindow(weak_network_, idle);
        EnableWindow(video_codec_, idle && weak_network);
        EnableWindow(fixed_quality_, idle && !weak_network);
        EnableWindow(quality_, idle && !weak_network && fixed_quality);
        SetWindowTextW(bitrate_label_, weak_network ? L"上限 Mbps" : L"网络 Mbps");
        SetWindowTextW(mode_hint_, weak_network
            ? L"本次使用 CBR，码率为上限；固定质量设置保留但不生效。\n"
              L"主机不支持首选编码时会尝试其它本机可用的编码；可切回原版 AV1。"
            : L"未勾选时使用默认的低延迟 DataChannel。损失清晰度可接受时，可尝试弱网模式。");
    }

    template <typename Function>
    void begin_task(TaskKind kind, Function function) {
        if (task_kind_ != TaskKind::None) return;
        if (task_.valid()) task_.get();
        task_kind_ = kind;
        update_controls();
        task_ = std::async(std::launch::async, [kind, function = std::move(function)]() mutable {
            try {
                TaskResult result = function();
                result.kind = kind;
                return result;
            } catch (const std::exception& error) {
                return TaskResult{.kind = kind, .error = error.what()};
            }
        });
    }

    void begin_restore() {
        const ClientIdentity identity = *identity_;
        set_status("正在恢复登录…");
        begin_task(TaskKind::Restore, [identity] {
            AccountClient account(identity.server_origin);
            TaskResult result;
            result.tokens = account.refresh(identity.refresh_token);
            result.hosts = account.hosts(result.tokens->access_token);
            return result;
        });
    }

    void begin_login() {
        const std::string server = narrow(control_text(server_));
        set_status("正在创建浏览器授权请求…");
        begin_task(TaskKind::StartAuthorization, [server] {
            AccountClient account(server);
            TaskResult result;
            result.authorization = account.start_device_authorization("remoe Windows client");
            return result;
        });
    }

    void begin_poll() {
        const std::string server = server_origin_;
        const DeviceAuthorization authorization = *authorization_;
        begin_task(TaskKind::PollAuthorization, [server, authorization] {
            AccountClient account(server);
            TaskResult result;
            const auto polled = account.poll_device_authorization(authorization);
            if (!polled.pending) {
                result.tokens = polled.tokens;
                result.hosts = account.hosts(polled.tokens.access_token);
            }
            return result;
        });
    }

    void begin_refresh() {
        const ClientIdentity identity = *identity_;
        set_status("正在刷新电脑列表…");
        begin_task(TaskKind::RefreshHosts, [identity] {
            AccountClient account(identity.server_origin);
            TaskResult result;
            result.tokens = account.refresh(identity.refresh_token);
            result.hosts = account.hosts(result.tokens->access_token);
            return result;
        });
    }

    void begin_connect() {
        if (task_kind_ != TaskKind::None || session_running_ || !identity_) return;
        const int selected = static_cast<int>(SendMessageW(hosts_list_, LB_GETCURSEL, 0, 0));
        if (selected < 0 || static_cast<std::size_t>(selected) >= hosts_.size()) return;
        try {
            ClientOptions selection;
            read_session_options(selection);
            pending_selection_ = std::move(selection);
        } catch (const std::exception& error) {
            set_status(error.what());
            return;
        }
        const ClientIdentity identity = *identity_;
        const std::string host_id = hosts_[static_cast<std::size_t>(selected)].id;
        set_status("正在创建安全连接…");
        begin_task(TaskKind::Connect, [identity, host_id] {
            AccountClient account(identity.server_origin);
            TaskResult result;
            result.tokens = account.refresh(identity.refresh_token);
            result.invite = account.connect_host(host_id, result.tokens->access_token);
            return result;
        });
    }

    void begin_direct_connect() {
        if (task_kind_ != TaskKind::None || session_running_) return;
        try {
            ClientOptions selection;
            selection.direct_host = narrow(control_text(direct_host_));
            selection.direct_port = static_cast<std::uint16_t>(control_u32(direct_port_, 1, 65535, "port"));
            selection.direct_key = narrow(control_text(direct_key_));
            if (!valid_direct_address(selection.direct_host)) throw std::runtime_error("请输入 IP 或域名；不要填写 https://、端口或方括号（端口单独填写）");
            if (!valid_direct_key(selection.direct_key)) throw std::runtime_error("密钥必须为双方相同的 64 位十六进制随机密钥");
            read_session_options(selection);
            if (SendMessageW(remember_direct_, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                save_direct_client_profile({selection.direct_host, selection.direct_port, selection.direct_key});
                saved_direct_key_loaded_ = true;
            } else {
                delete_direct_client_profile();
            }
            pending_selection_ = std::move(selection);
            start_remote_session({});
        } catch (const std::exception& error) { set_status(error.what()); }
    }

    void forget_direct_key(bool clear_input) {
        if (session_running_ || task_kind_ != TaskKind::None) return;
        try {
            delete_direct_client_profile();
            SendMessageW(remember_direct_, BM_SETCHECK, BST_UNCHECKED, 0);
            saved_direct_key_loaded_ = false;
            if (clear_input) {
                SetWindowTextW(direct_key_, L"");
                if (!pending_selection_.direct_key.empty()) {
                    SecureZeroMemory(pending_selection_.direct_key.data(), pending_selection_.direct_key.size());
                    pending_selection_.direct_key.clear();
                }
            }
            set_status("已删除本机保存的直连地址和密钥。不会更改 Host 的密钥。");
        } catch (const std::exception& error) {
            SendMessageW(remember_direct_, BM_SETCHECK, BST_CHECKED, 0);
            set_status(error.what());
        }
    }

    void begin_logout() {
        const ClientIdentity identity = *identity_;
        set_status("正在退出登录…");
        begin_task(TaskKind::Logout, [identity] {
            AccountClient(identity.server_origin).logout(identity.refresh_token);
            return TaskResult{};
        });
    }

    void replace_hosts(std::vector<AccountHost> hosts) {
        hosts_ = std::move(hosts);
        SendMessageW(hosts_list_, LB_RESETCONTENT, 0, 0);
        for (const auto& host : hosts_) {
            const std::wstring label = widen(host.name) + (host.online ? L"  · 在线" : L"  · 离线");
            SendMessageW(hosts_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        }
        if (!hosts_.empty()) SendMessageW(hosts_list_, LB_SETCURSEL, 0, 0);
    }

    void start_remote_session(std::string invite) {
        pending_selection_.signaling_url = std::move(invite);
        const ClientOptions selection = pending_selection_;
        SendMessageW(receive_audio_, BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(clipboard_files_, BM_SETCHECK, BST_UNCHECKED, 0);
        session_running_ = true;
        set_status("远程会话已在最大化窗口中启动；关闭播放窗口即可断开。");
        update_controls();
        session_task_ = std::async(std::launch::async,
            [callback = start_session_, selection] {
                try {
                    callback(selection);
                    return std::string{};
                } catch (const std::exception& error) {
                    return std::string(error.what());
                }
            });
    }

    void finish_remote_session() {
        const std::string error = session_task_.get();
        session_running_ = false;
        set_status(error.empty() ? "远程会话已断开，可以重新连接。"
                                 : "远程会话失败：" + error);
        update_controls();
    }

    void finish_task() {
        TaskResult result = task_.get();
        task_kind_ = TaskKind::None;
        if (!result.error.empty()) {
            if (result.kind == TaskKind::Restore) {
                delete_client_identity();
                identity_.reset();
                access_token_.clear();
                replace_hosts({});
                set_status("登录已失效，请重新使用 passkey 登录：" + result.error);
            } else {
                if (result.kind == TaskKind::PollAuthorization) authorization_.reset();
                set_status(result.error);
            }
            update_controls();
            return;
        }
        if (result.kind == TaskKind::StartAuthorization) {
            authorization_ = std::move(result.authorization);
            server_origin_ = AccountClient(narrow(control_text(server_))).server_origin();
            SetWindowTextW(server_, widen(server_origin_).c_str());
            const auto opened = ShellExecuteW(window_, L"open",
                widen(authorization_->verification_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(opened) <= 32) {
                authorization_.reset();
                set_status("无法打开系统浏览器，请检查 Windows 默认浏览器设置。");
                update_controls();
                return;
            }
            next_poll_ = std::chrono::steady_clock::now();
            set_status("请在浏览器中使用 passkey 登录并允许此 Client。授权码：" +
                       authorization_->user_code);
        } else if (result.kind == TaskKind::PollAuthorization) {
            if (result.tokens) {
                access_token_ = result.tokens->access_token;
                identity_ = ClientIdentity{server_origin_, result.tokens->refresh_token};
                save_client_identity(*identity_);
                authorization_.reset();
                replace_hosts(std::move(result.hosts));
                set_status("登录成功。请选择一台在线电脑。");
            } else {
                next_poll_ = std::chrono::steady_clock::now() +
                    std::chrono::seconds(authorization_->poll_interval);
            }
        } else if (result.kind == TaskKind::Restore || result.kind == TaskKind::RefreshHosts) {
            access_token_ = result.tokens->access_token;
            server_origin_ = identity_->server_origin;
            replace_hosts(std::move(result.hosts));
            set_status("已登录。请选择一台在线电脑。");
        } else if (result.kind == TaskKind::Connect) {
            access_token_ = result.tokens->access_token;
            start_remote_session(std::move(result.invite));
        } else if (result.kind == TaskKind::Logout) {
            delete_client_identity();
            identity_.reset();
            access_token_.clear();
            server_origin_.clear();
            replace_hosts({});
            set_status("已退出登录。");
        }
        update_controls();
    }

    LRESULT handle_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE:
            create_controls();
            SetTimer(window_, 1, 200, nullptr);
            return 0;
        case WM_DPICHANGED: {
            const UINT previous_dpi = dpi_;
            dpi_ = HIWORD(wparam);
            const auto* suggested = reinterpret_cast<RECT*>(lparam);
            SetWindowPos(window_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            struct ScaleContext { HWND parent; UINT from; UINT to; } context{
                window_, previous_dpi, dpi_};
            EnumChildWindows(window_, [](HWND child, LPARAM parameter) -> BOOL {
                const auto& scale_context = *reinterpret_cast<ScaleContext*>(parameter);
                RECT rectangle{};
                GetWindowRect(child, &rectangle);
                MapWindowPoints(HWND_DESKTOP, scale_context.parent,
                                reinterpret_cast<POINT*>(&rectangle), 2);
                SetWindowPos(child, nullptr,
                    MulDiv(rectangle.left, scale_context.to, scale_context.from),
                    MulDiv(rectangle.top, scale_context.to, scale_context.from),
                    MulDiv(rectangle.right - rectangle.left, scale_context.to, scale_context.from),
                    MulDiv(rectangle.bottom - rectangle.top, scale_context.to, scale_context.from),
                    SWP_NOACTIVATE | SWP_NOZORDER);
                return TRUE;
            }, reinterpret_cast<LPARAM>(&context));
            create_font();
            EnumChildWindows(window_, [](HWND child, LPARAM font) -> BOOL {
                SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
                return TRUE;
            }, reinterpret_cast<LPARAM>(font_));
            return 0;
        }
        case WM_TIMER:
            if (task_kind_ != TaskKind::None && task_.valid() &&
                task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                finish_task();
            } else if (session_running_ && session_task_.valid() &&
                       session_task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                finish_remote_session();
            } else if (task_kind_ == TaskKind::None && authorization_ &&
                       std::chrono::steady_clock::now() >= next_poll_) {
                begin_poll();
            }
            return 0;
        case WM_COMMAND:
            if (HIWORD(wparam) == EN_CHANGE) {
                const auto control = LOWORD(wparam);
                if ((control == kDirectHost || control == kDirectPort) && saved_direct_key_loaded_) {
                    saved_direct_key_loaded_ = false;
                    SetWindowTextW(direct_key_, L""); // Never send an auto-filled PSK to an edited endpoint.
                    set_status("地址或端口已改变，请重新输入对应 Host 的密钥。");
                } else if (control == kDirectKey) {
                    saved_direct_key_loaded_ = false;
                }
            }
            if (HIWORD(wparam) == LBN_SELCHANGE && LOWORD(wparam) == kHostList) update_controls();
            else if (HIWORD(wparam) == BN_CLICKED) {
                switch (LOWORD(wparam)) {
                case kLoginButton: begin_login(); break;
                case kRefreshButton: begin_refresh(); break;
                case kConnectButton: begin_connect(); break;
                case kDirectConnect: begin_direct_connect(); break;
                case kForgetDirect: forget_direct_key(true); break;
                case kRememberDirect:
                    if (SendMessageW(remember_direct_, BM_GETCHECK, 0, 0) != BST_CHECKED) forget_direct_key(false);
                    break;
                case kLogoutButton: begin_logout(); break;
                case kFixedQualityCheck:
                case kReceiveAudioCheck:
                case kWeakNetworkCheck: update_controls(); break;
                }
            }
            return 0;
        case WM_CLOSE:
            if (session_running_) {
                set_status("请先关闭远程播放窗口，再退出 remoe client。");
                return 0;
            }
            try { remember_video_settings(read_session_preferences()); } catch (...) {}
            DestroyWindow(window_);
            return 0;
        case WM_DESTROY:
            KillTimer(window_, 1);
            if (font_owned_ && font_) DeleteObject(font_);
            font_ = nullptr;
            font_owned_ = false;
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window_, message, wparam, lparam);
        }
    }

    HWND window_ = nullptr;
    HWND server_ = nullptr;
    HWND login_ = nullptr;
    HWND hosts_list_ = nullptr;
    HWND refresh_ = nullptr;
    HWND connect_ = nullptr;
    HWND logout_ = nullptr;
    HWND fps_ = nullptr;
    HWND bitrate_ = nullptr;
    HWND bitrate_label_ = nullptr;
    HWND weak_network_ = nullptr;
    HWND mode_hint_ = nullptr;
    HWND video_codec_ = nullptr;
    HWND scale_ = nullptr;
    HWND fixed_quality_ = nullptr;
    HWND quality_ = nullptr;
    HWND receive_audio_ = nullptr;
    HWND audio_bitrate_ = nullptr;
    std::uint32_t audio_bitrate_kbps_ = 96;
    HWND clipboard_files_ = nullptr;
    HWND status_ = nullptr;
    HWND direct_host_ = nullptr, direct_port_ = nullptr, direct_key_ = nullptr, direct_connect_ = nullptr;
    HWND remember_direct_ = nullptr, forget_direct_ = nullptr;
    bool saved_direct_key_loaded_ = false;
    HFONT font_ = nullptr;
    bool font_owned_ = false;
    UINT dpi_ = 96;
    TaskKind task_kind_ = TaskKind::None;
    std::future<TaskResult> task_;
    std::future<std::string> session_task_;
    ClientVideoMode initial_mode_;
    ClientCodecPreference initial_codec_;
    std::function<void(const ClientOptions&)> start_session_;
    bool session_running_ = false;
    std::optional<ClientIdentity> identity_;
    std::optional<DeviceAuthorization> authorization_;
    std::chrono::steady_clock::time_point next_poll_{};
    std::string server_origin_;
    std::string access_token_;
    std::vector<AccountHost> hosts_;
    ClientOptions pending_selection_;
};

}  // namespace

void show_client_launcher(ClientVideoMode initial_mode,
                          ClientCodecPreference initial_codec,
                          std::function<void(const ClientOptions&)> start_session) {
    LauncherWindow(initial_mode, initial_codec, std::move(start_session)).show();
}

}  // namespace remoe
