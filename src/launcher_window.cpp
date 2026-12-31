#include "launcher_window.h"

#include "account_client.h"
#include "client_identity.h"
#include "client_session_error.h"
#include "resource.h"
#include "video_decoder.h"
#include "video_preferences.h"
#include "video_window.h"

#include <windows.h>
#include <shellapi.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <future>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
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
constexpr int kHostListHint = 112;
constexpr int kHostListTitle = 113;
constexpr int kSeparator = 114;
constexpr int kCodecCombo = 115;
constexpr int kReceiveAudioCheck = 120;
constexpr int kAudioBitrateEdit = 121;
constexpr int kWeakNetworkCheck = 122;
constexpr int kFilesCheck = 123;
#if REMOE_ENABLE_PAIRED_DIRECT
constexpr int kDirectModeCheck = 116;
constexpr int kDirectAddressEdit = 117;
constexpr int kDirectPortEdit = 118;
constexpr int kDirectKeyEdit = 119;
constexpr int kRememberDirect = 124;
constexpr int kForgetDirect = 125;
#endif

// ─────────────────────────────────────────────────────────────────────────────
// Appearance constants (2026-09-28). This file is the native client's launcher
// only — nothing here reaches the host or the Android client.
//
// The old layout was bare Win32 defaults: the system fallback font (so CJK and
// Latin came from different faces), every control a different height, and a
// single flat status line with no distinction between "working on it" and
// "this failed". These constants plus the grid in create_controls() fix that
// without introducing owner-drawn buttons or any new dependency.
// ─────────────────────────────────────────────────────────────────────────────
constexpr COLORREF kTextPrimary = RGB(0x1F, 0x24, 0x2B);
constexpr COLORREF kTextSecondary = RGB(0x66, 0x6E, 0x7A);
constexpr COLORREF kTextError = RGB(0xC6, 0x28, 0x28);
constexpr COLORREF kRowBackground = RGB(0xFF, 0xFF, 0xFF);
constexpr COLORREF kRowSelected = RGB(0xE4, 0xEE, 0xFD);
constexpr COLORREF kRowOnline = RGB(0x2E, 0x7D, 0x32);
constexpr COLORREF kRowOffline = RGB(0x9E, 0x9E, 0x9E);

// Layout grid, all in 96-dpi units and scaled by scale().
constexpr int kWindowWidth = 640;
constexpr int kWindowHeight = 548;
constexpr int kMargin = 24;
constexpr int kContentWidth = kWindowWidth - 2 * kMargin; // 592
constexpr int kControlHeight = 30;
constexpr int kRowHeight = 34;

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
    LauncherWindow(std::function<void(const ClientLaunchSelection&)> start_session,
                   std::string initial_codec)
        : start_session_(std::move(start_session)),
          initial_codec_(std::move(initial_codec)) {}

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
        RECT rectangle{0, 0, scale(kWindowWidth), scale(kWindowHeight)};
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

    // Combo box order: automatic, AV1, H265, H264.
    static int codec_choice_index(const std::string& name) {
        if (name == "av1") return 1;
        if (name == "h265" || name == "hevc") return 2;
        if (name == "h264" || name == "avc") return 3;
        return 0; // auto, and anything unrecognised
    }

    // ── This machine's decoding capability ───────────────────────────────────────────────
    //
    // Same entry point and same criterion as client_main.cpp's --list-decoders: a codec counts
    // as available only when a decoder was actually CONSTRUCTED for it, never because a
    // capability flag said so. It lives in the launcher so that "this machine cannot decode it"
    // is visible at the moment the choice is made.
    //
    // Before this, picking a codec this machine had no decoder for produced a session that
    // failed part-way through building the decoder: the user saw "the connection closed" and
    // had no way to tell that their own choice caused it — while "automatic" always worked,
    // because its mask comes from exactly this probe. That asymmetry is the tell.
    //
    // If the probe cannot run (no D3D11 device), local_codecs_ stays empty: nothing is
    // annotated and nothing is blocked. Saying nothing beats asserting "cannot decode" wrongly.
    void probe_local_codecs() {
        // ★★ This runs while the window is still being created (WM_CREATE), so it must not be
        // able to take the window down with it. probe_video_decoders() already catches
        // std::exception per backend; this outer guard covers everything else. A probe that
        // cannot run simply leaves the picker unannotated — which is a far better outcome than
        // a client that starts and immediately disappears.
        //
        // That is not hypothetical: on 2026-09-29 an exception escaping the NVIDIA backend took
        // the whole process with it, and the visible symptom was exactly "double-click, a
        // process appears for a moment, then nothing".
        try {
            const auto device = VideoWindow::create_render_device();
            local_codecs_ = probe_video_decoders(device.Get());
        } catch (...) {
            // Leave local_codecs_ empty: nothing is annotated and nothing is blocked.
            local_codecs_.clear();
        }
    }

    // True when the probe did not run — "available" is the safe default, as with has_monitor.
    [[nodiscard]] bool local_can_decode(VideoCodec codec) const {
        for (const DecoderSupport& entry : local_codecs_) {
            if (entry.codec == codec) return entry.available();
        }
        return true;
    }

    // What this machine CAN decode, in preference order (AV1 > H265 > H264). That is exactly
    // the range the negotiation can settle on, so it is what a user who picked something
    // undecodable needs to be told.
    [[nodiscard]] std::string local_decodable_list() const {
        std::string list;
        for (const VideoCodec codec : {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264}) {
            if (!local_can_decode(codec)) continue;
            if (!list.empty()) list += "、";
            list += codec_name(codec);
        }
        return list.empty() ? std::string("（无）") : list;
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
                     int x, int y, int width, int height, int id = 0, HFONT font = nullptr) {
        HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style,
                                       scale(x), scale(y), scale(width), scale(height), window_,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT,
                     reinterpret_cast<WPARAM>(font ? font : font_), TRUE);
        return control;
    }

    // The stock lfMessageFont is Segoe UI, which has no CJK coverage: Windows then
    // font-links the Chinese glyphs to a different face, so a mixed line renders in
    // two styles. Naming a CJK-first UI face keeps a line visually consistent.
    HFONT make_font(int points, int weight) const {
        return CreateFontW(-MulDiv(points, static_cast<int>(dpi_), 72), 0, 0, 0, weight,
                           FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    }

    void create_fonts() {
        if (font_owned_) {
            if (font_) DeleteObject(font_);
            if (title_font_) DeleteObject(title_font_);
        }
        font_ = make_font(9, FW_NORMAL);
        title_font_ = make_font(10, FW_SEMIBOLD);
        font_owned_ = font_ != nullptr;
        if (!font_) font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        if (!title_font_) title_font_ = font_;
    }

    void create_brushes() {
        destroy_brushes();
        window_brush_ = CreateSolidBrush(GetSysColor(COLOR_WINDOW));
        row_brush_ = CreateSolidBrush(kRowBackground);
        selected_brush_ = CreateSolidBrush(kRowSelected);
        online_brush_ = CreateSolidBrush(kRowOnline);
        offline_brush_ = CreateSolidBrush(kRowOffline);
    }

    void destroy_brushes() {
        for (HBRUSH* brush : {&window_brush_, &row_brush_, &selected_brush_,
                              &online_brush_, &offline_brush_}) {
            if (*brush) DeleteObject(*brush);
            *brush = nullptr;
        }
    }

    void create_controls() {
        create_fonts();
        create_brushes();

        const int margin = kMargin;
        const int content = kContentWidth;

        // ── row 1: signalling server + passkey login ──────────────────────────
        const int server_row_y = 20;
#if REMOE_ENABLE_PAIRED_DIRECT
        account_server_label_ =
#endif
        add_control(L"STATIC", L"信令服务器", SS_LEFT, margin, server_row_y + 6, 76,
                    kControlHeight - 8);
        const int login_width = 124;
        server_ = add_control(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, margin + 76 + 8,
                              server_row_y, content - 76 - 8 - login_width - 8, kControlHeight,
                              kServerEdit);
        login_ = add_control(L"BUTTON", L"使用 passkey 登录", BS_PUSHBUTTON,
                             margin + content - login_width, server_row_y - 1, login_width,
                             kControlHeight + 2, kLoginButton);

        // ── row 2: host list heading ─────────────────────────────────────────
        const int title_y = 64;
        title_ = add_control(L"STATIC", L"我的电脑", SS_LEFT, margin, title_y, 200, 22,
                             kHostListTitle, title_font_);

        // ── host list (owner-drawn rows: status dot + name + state) ──────────
        // No LBS_HASSTRINGS: the rows are rendered from hosts_ by draw_host_row(),
        // so the item payload stays unused (see replace_hosts).
        const int list_y = 92;
        const int list_height = 196;
        hosts_list_ = add_control(L"LISTBOX", L"",
                                  WS_BORDER | WS_VSCROLL | LBS_NOTIFY |
                                      LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT,
                                  margin, list_y, content, list_height, kHostList);
        // Sits on top of the empty list so the panel never reads as "broken".
        empty_hint_ = add_control(L"STATIC", L"", SS_CENTER | SS_NOPREFIX,
                                  margin + 6, list_y + list_height / 2 - 26, content - 32, 52,
                                  kHostListHint);

        // ── row 3: stream parameters, four equal columns ─────────────────────
        const int params_y = 302;
        const int column = (content + 8) / 4; // 150
        struct LabelEdit {
            const wchar_t* label;
            const wchar_t* value;
            int id;
            int label_width;
        };
        const LabelEdit fields[] = {
            {L"FPS", L"60", kFpsEdit, 68},
            {L"网络 Mbps", L"20", kBitrateEdit, 68},
            {L"缩放 %", L"100", kScaleEdit, 68},
        };
        for (int index = 0; index < 3; ++index) {
            const int x = margin + index * column;
            add_control(L"STATIC", fields[index].label, SS_LEFT, x, params_y + 6,
                        fields[index].label_width - 4, kControlHeight - 8);
            HWND* target = index == 0 ? &fps_ : (index == 1 ? &bitrate_ : &scale_);
            *target = add_control(L"EDIT", fields[index].value, WS_BORDER | ES_NUMBER,
                                  x + fields[index].label_width, params_y,
                                  column - fields[index].label_width - 10, kControlHeight,
                                  fields[index].id);
        }
        const int quality_x = margin + 3 * column;
        fixed_quality_ = add_control(L"BUTTON", L"固定质量", BS_AUTOCHECKBOX,
                                     quality_x, params_y - 1, 76, kControlHeight + 2,
                                     kFixedQualityCheck);
        quality_ = add_control(L"EDIT", L"28", WS_BORDER | ES_NUMBER,
                               quality_x + 76, params_y, content - 3 * column - 76,
                               kControlHeight, kQualityEdit);

        // ── row 4: codec choice ──────────────────────────────────────────────
        // ★ A plain COMBOBOX on purpose: Android draws its own picker because it has to, while
        // Windows has a native control that already behaves correctly with the keyboard, the
        // wheel and high DPI — and this is a settings picker, not the look of the remote picture.
        // "自动" lets the host choose the best of what this machine can decode; the other entries
        // force exactly one codec, which restricts the SDP offer (rule 72: the offer decides).
        const int codec_y = 342;
        add_control(L"STATIC", L"编解码", SS_LEFT, margin, codec_y + 6, 68, kControlHeight - 8);
        codec_ = add_control(L"COMBOBOX", L"", WS_BORDER | CBS_DROPDOWNLIST | WS_VSCROLL,
                             margin + 68, codec_y, 300, 180, kCodecCombo);
        // ★ Probe once, here, so every entry can say whether THIS machine can decode it.
        // "Not supported has to be visible" — the same principle as the Android picker, which
        // keeps the unusable rows in the list and writes the reason next to them instead of
        // removing them. An unavailable entry stays SELECTABLE on purpose: the picker warns at
        // connect time and offers the alternatives, rather than silently refusing the choice.
        probe_local_codecs();
        {
            // ★ Index order must stay {auto, AV1, H265, H264} — codec_names[] and codec_values[]
            // in begin_connect() are indexed by it.
            const wchar_t* const labels[] = {L"自动（主机选最优）", L"AV1", L"H265 (HEVC)", L"H264"};
            const VideoCodec codecs[] = {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264};
            for (int index = 0; index < 4; ++index) {
                std::wstring label = labels[index];
                if (!local_codecs_.empty()) {
                    if (index == 0) label = L"自动（本机可解 " + widen(local_decodable_list()) + L"）";
                    else label += local_can_decode(codecs[index - 1]) ? L" · 本机可解" : L" · 未检测到解码器";
                }
                SendMessageW(codec_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            }
        }
        SendMessageW(codec_, CB_SETCURSEL, codec_choice_index(initial_codec_), 0);
        // The dropdown shows the annotated labels, so it needs to be wide enough for them.
        SendMessageW(codec_, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(scale(300)), 0);
        add_control(L"STATIC", L"（改完下次连接生效）", SS_LEFT, margin + 376, codec_y + 6, 216,
                    kControlHeight - 8);

        // Connection-scoped options: neither permission is restored from disk.
        const int options_y = 377;
#if defined(REMOE_ENABLE_SYSTEM_AUDIO) && REMOE_ENABLE_SYSTEM_AUDIO
        constexpr const wchar_t* audio_label = L"接收声音";
#else
        constexpr const wchar_t* audio_label = L"声音（不可用）";
#endif
        receive_audio_ = add_control(L"BUTTON", audio_label, BS_AUTOCHECKBOX,
                                     margin, options_y, 126, kControlHeight, kReceiveAudioCheck);
        add_control(L"STATIC", L"Opus kbps", SS_LEFT, margin + 130, options_y + 6, 82, kControlHeight - 8);
        audio_bitrate_ = add_control(L"EDIT", L"96", WS_BORDER | ES_NUMBER,
                                     margin + 215, options_y, 55, kControlHeight, kAudioBitrateEdit);
        weak_network_ = add_control(L"BUTTON", L"弱网模式（仅 CBR）", BS_AUTOCHECKBOX,
                                     margin + 286, options_y, 164, kControlHeight, kWeakNetworkCheck);
        files_ = add_control(L"BUTTON", L"文件剪贴板 / 下载", BS_AUTOCHECKBOX,
                             margin + 456, options_y, content - 456, kControlHeight, kFilesCheck);

        // ── row 5: actions ───────────────────────────────────────────────────
        const int buttons_y = 414;
        refresh_ = add_control(L"BUTTON", L"刷新", BS_PUSHBUTTON, margin, buttons_y, 88, 32,
                               kRefreshButton);
        connect_ = add_control(L"BUTTON", L"连接", BS_DEFPUSHBUTTON, margin + 96, buttons_y, 112,
                               32, kConnectButton);
        logout_ = add_control(L"BUTTON", L"退出登录", BS_PUSHBUTTON, margin + 216, buttons_y, 104,
                              32, kLogoutButton);
#if REMOE_ENABLE_PAIRED_DIRECT
        direct_mode_check_ = add_control(L"BUTTON", L"使用认证直连（无需账号）", BS_AUTOCHECKBOX,
                                         margin + 340, buttons_y, content - 340, 32, kDirectModeCheck);
        create_direct_controls();
#endif

        // ── separator + status line ──────────────────────────────────────────
        add_control(L"STATIC", L"", SS_ETCHEDHORZ, margin, 458, content, 2, kSeparator);
        status_ = add_control(L"STATIC", L"请输入服务器地址并使用 passkey 登录。", SS_LEFT,
                              margin, 468, content, 56, kStatusText);

        video_preferences_ = load_video_preferences();
        restore_video_preferences();
        update_controls();
        if (const auto identity = load_client_identity()) {
            identity_ = identity;
            SetWindowTextW(server_, widen(identity->server_origin).c_str());
            begin_restore();
        }
#if REMOE_ENABLE_PAIRED_DIRECT
        if (auto profile = load_direct_client_profile()) {
            SetWindowTextW(direct_address_, widen(profile->host).c_str());
            SetWindowTextW(direct_port_, std::to_wstring(profile->port).c_str());
            auto key = widen(profile->key);
            SecureZeroMemory(profile->key.data(), profile->key.size());
            SetWindowTextW(direct_key_, key.c_str());
            SecureZeroMemory(key.data(), key.size() * sizeof(wchar_t));
            SendMessageW(direct_key_, EM_EMPTYUNDOBUFFER, 0, 0);
            SendMessageW(remember_direct_, BM_SETCHECK, BST_CHECKED, 0);
            saved_direct_key_loaded_ = true;
            if (!identity_) {
                SendMessageW(direct_mode_check_, BM_SETCHECK, BST_CHECKED, 0);
                change_connection_mode();
            }
        }
#endif
        update_empty_hint();
    }

#if REMOE_ENABLE_PAIRED_DIRECT
    void create_direct_controls() {
        constexpr int label_width = 180;
        constexpr int field_x = kMargin + label_width;
        constexpr int field_width = kContentWidth - label_width;
        direct_title_ = add_control(L"STATIC", L"连接到已启用认证直连的主机", SS_LEFT,
                                    kMargin, 24, kContentWidth, 24, 0, title_font_);
        direct_labels_[0] = add_control(L"STATIC", L"主机 IP / 域名", SS_LEFT,
                                        kMargin, 67, label_width, 24);
        direct_address_ = add_control(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL,
                                      field_x, 61, field_width, kControlHeight, kDirectAddressEdit);
        direct_labels_[1] = add_control(L"STATIC", L"主机直连端口", SS_LEFT,
                                        kMargin, 107, label_width, 24);
        direct_port_ = add_control(L"EDIT", L"5000", WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL,
                                   field_x, 101, 100, kControlHeight, kDirectPortEdit);
        direct_labels_[2] = add_control(L"STATIC", L"认证密钥（64 个十六进制字符）", SS_LEFT,
                                        kMargin, 147, label_width, 24);
        direct_key_ = add_control(L"EDIT", L"", WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL,
                                  field_x, 141, field_width, kControlHeight, kDirectKeyEdit);
        direct_labels_[3] = add_control(L"STATIC",
            L"IPv6 地址不加方括号，端口另填。直连失败不会改用账号或邀请。",
            SS_LEFT, kMargin, 196, kContentWidth, 28);
        remember_direct_ = add_control(L"BUTTON", L"连接时记住地址和密钥（本机加密）", BS_AUTOCHECKBOX,
                                       kMargin, 232, 315, kControlHeight, kRememberDirect);
        forget_direct_ = add_control(L"BUTTON", L"忘记密钥", BS_PUSHBUTTON,
                                     kMargin + 330, 232, 120, kControlHeight, kForgetDirect);
        // Allow one extra character so oversized input fails validation rather than
        // turning into a valid-looking credential or port through truncation.
        SendMessageW(direct_address_, EM_SETLIMITTEXT, 255, 0);
        SendMessageW(direct_port_, EM_SETLIMITTEXT, 6, 0);
        SendMessageW(direct_key_, EM_SETLIMITTEXT, kDirectClientKeyCharacters + 1, 0);
        update_connection_mode();
    }

    void clear_direct_key_control() noexcept {
        if (!direct_key_) return;
        saved_direct_key_loaded_ = false;
        SetWindowTextW(direct_key_, L"");
        SendMessageW(direct_key_, EM_EMPTYUNDOBUFFER, 0, 0);
    }

    void forget_direct_key(bool clear_input) {
        SendMessageW(remember_direct_, BM_SETCHECK, BST_UNCHECKED, 0);
        if (clear_input) clear_direct_key_control();
        try {
            delete_direct_client_profile();
            set_status("已删除本机保存的直连密钥。");
        } catch (...) {
            set_status("无法删除本机已保存的直连密钥。本次不会保存。", true);
        }
    }

    void update_connection_mode() {
        for (const HWND control : {account_server_label_, server_, login_, title_, hosts_list_,
                                   refresh_, logout_}) {
            ShowWindow(control, direct_mode_ ? SW_HIDE : SW_SHOWNA);
        }
        for (const HWND control : {direct_title_, direct_address_, direct_port_, direct_key_,
                                   remember_direct_, forget_direct_}) {
            ShowWindow(control, direct_mode_ ? SW_SHOWNA : SW_HIDE);
        }
        for (const HWND label : direct_labels_) ShowWindow(label, direct_mode_ ? SW_SHOWNA : SW_HIDE);
        SetWindowTextW(connect_, direct_mode_ ? L"IP 直连" : L"连接");
        update_empty_hint();
    }

    void change_connection_mode() {
        if (task_kind_ != TaskKind::None || session_running_) return;
        direct_mode_ = SendMessageW(direct_mode_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        update_connection_mode();
        update_controls();
        if (direct_mode_) set_status("点击 IP 直连才会连接，无需登录账号。");
        else if (authorization_) set_status("请继续在浏览器中使用 passkey 登录。授权码：" +
                                            authorization_->user_code);
        else if (identity_) set_status("已登录。请选择一台在线电脑。");
        else set_status("请输入服务器地址并使用 passkey 登录。");
    }
#endif

    void set_status(std::string_view value, bool is_error = false) {
        status_error_ = is_error;
        SetWindowTextW(status_, widen(value).c_str());
        InvalidateRect(status_, nullptr, TRUE);
    }

    void update_empty_hint() {
        if (!empty_hint_) return;
#if REMOE_ENABLE_PAIRED_DIRECT
        if (direct_mode_) {
            ShowWindow(empty_hint_, SW_HIDE);
            return;
        }
#endif
        if (!hosts_.empty()) {
            ShowWindow(empty_hint_, SW_HIDE);
            return;
        }
        SetWindowTextW(empty_hint_,
                       identity_ ? L"这台账号下还没有在线的电脑。\n请先在主机上登录并保持在线。"
                                 : L"尚未登录。\n填入信令服务器地址，然后使用 passkey 登录。");
        ShowWindow(empty_hint_, SW_SHOW);
        InvalidateRect(empty_hint_, nullptr, TRUE);
    }

    void update_controls() {
        const BOOL idle = task_kind_ == TaskKind::None && !session_running_;
#if REMOE_ENABLE_PAIRED_DIRECT
        const bool account_idle = idle && !direct_mode_;
        EnableWindow(direct_mode_check_, idle);
        for (const HWND field : {direct_address_, direct_port_, direct_key_, remember_direct_, forget_direct_}) {
            EnableWindow(field, idle && direct_mode_);
        }
#else
        const bool account_idle = idle;
#endif
        EnableWindow(server_, account_idle && !identity_.has_value());
        EnableWindow(login_, account_idle && !identity_.has_value());
        EnableWindow(refresh_, account_idle && identity_.has_value());
        EnableWindow(logout_, account_idle && identity_.has_value());
        const int selected = static_cast<int>(SendMessageW(hosts_list_, LB_GETCURSEL, 0, 0));
        const bool host_online = selected >= 0 && static_cast<std::size_t>(selected) < hosts_.size() &&
                                 hosts_[static_cast<std::size_t>(selected)].online;
        EnableWindow(connect_, idle && (
#if REMOE_ENABLE_PAIRED_DIRECT
            direct_mode_ ||
#endif
            (identity_.has_value() && host_online)));
        const bool fixed_quality = checked(fixed_quality_);
        if (fixed_quality) SendMessageW(weak_network_, BM_SETCHECK, BST_UNCHECKED, 0);
        EnableWindow(bitrate_, idle);
        EnableWindow(quality_, idle && fixed_quality);
        EnableWindow(weak_network_, idle && !fixed_quality);
        EnableWindow(files_, idle);
#if defined(REMOE_ENABLE_SYSTEM_AUDIO) && REMOE_ENABLE_SYSTEM_AUDIO
        EnableWindow(receive_audio_, idle);
        EnableWindow(audio_bitrate_, idle && checked(receive_audio_));
#else
        EnableWindow(receive_audio_, FALSE);
        EnableWindow(audio_bitrate_, FALSE);
#endif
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

    static bool checked(HWND control) {
        return SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    }

    void restore_video_preferences() {
        auto show_value = [](HWND control, std::uint32_t value) {
            SetWindowTextW(control, std::to_wstring(value).c_str());
        };
        show_value(fps_, video_preferences_.fps);
        show_value(bitrate_, video_preferences_.bitrate_mbps);
        show_value(scale_, video_preferences_.scale_percent);
        show_value(quality_, video_preferences_.quality);
        show_value(audio_bitrate_, video_preferences_.audio_bitrate_kbps);
        SendMessageW(fixed_quality_, BM_SETCHECK, video_preferences_.fixed_quality ? BST_CHECKED : BST_UNCHECKED, 0);
    }

    VideoPreferences read_video_controls(bool receive_audio) const {
        auto audio_bitrate = video_preferences_.audio_bitrate_kbps;
        try {
            audio_bitrate = control_u32(audio_bitrate_, 6, 510, "Opus kbps (6-510)");
        } catch (const std::runtime_error&) {
            if (receive_audio) throw;
        }
        return {control_u32(fps_, 1, 240, "FPS"), control_u32(bitrate_, 1, 1000, "bitrate"),
                control_u32(scale_, 10, 100, "scale"), checked(fixed_quality_),
                control_u32(quality_, 1, 51, "quality"), audio_bitrate};
    }

    void remember_video_settings(const VideoPreferences& settings) {
        if (settings != video_preferences_ && save_video_preferences(settings)) video_preferences_ = settings;
    }

    bool read_stream_selection(ClientLaunchSelection& selection) {
        try {
#if defined(REMOE_ENABLE_SYSTEM_AUDIO) && REMOE_ENABLE_SYSTEM_AUDIO
            selection.receive_audio = checked(receive_audio_);
#else
            selection.receive_audio = false;
#endif
            const auto preferences = read_video_controls(selection.receive_audio);
            selection.fps = preferences.fps;
            selection.bitrate_mbps = preferences.bitrate_mbps;
            selection.scale_percent = preferences.scale_percent;
            selection.fixed_quality = preferences.fixed_quality;
            selection.quality = preferences.quality;
            selection.audio_bitrate_kbps = preferences.audio_bitrate_kbps;
            selection.weak_network = !preferences.fixed_quality && checked(weak_network_);
            selection.files = checked(files_);
            // "automatic" leaves the choice to the host; anything else forces one codec.
            static const char* const codec_names[] = {"auto", "av1", "h265", "h264"};
            static const VideoCodec codec_values[] = {VideoCodec::Av1, VideoCodec::H265,
                                                      VideoCodec::H264};
            const LRESULT codec_choice = SendMessageW(codec_, CB_GETCURSEL, 0, 0);
            const int codec_index =
                (codec_choice >= 0 && codec_choice < 4) ? static_cast<int>(codec_choice) : 0;
            selection.codec = codec_names[codec_index];

            // ★★ A codec THIS MACHINE cannot decode has to be caught here, with a reason.
            //
            // Until now such a choice produced a session that connected and then died while
            // building the decoder: the user saw "the connection closed" and could not tell
            // that their own choice had caused it — while "automatic" always worked, because
            // its mask comes from the probe. So: name the reason, list what this machine CAN
            // decode (exactly the range the negotiation can settle on), and offer to switch to
            // automatic. The forced choice stays reachable for anyone who wants to see the
            // failure for themselves.
            if (codec_index > 0 && !local_can_decode(codec_values[codec_index - 1])) {
                // ★ Direct-initialisation on purpose: std::string's constructor from
                // string_view is EXPLICIT, so `std::string name = codec_name(...)` fails with
                // C2440 ("cannot convert from std::string_view") — it looks like a type
                // mismatch but is really a missing pair of braces.
                // (Same family as the SDK traps in 技术实现-当前落地 §13.2.)
                const std::string name{codec_name(codec_values[codec_index - 1])};
                const std::wstring title = L"未检测到 " + widen(name) + L" 解码器";
                const std::string message =
                    "本机未检测到可用的 " + name + " 解码器，继续连接可能无法显示画面。\n\n"
                    "本机可解码：" + local_decodable_list() + "\n"
                    "（主机能编哪些要连上之后才知道；「自动」会在两者之间挑最优的。）\n\n"
                    "「是」= 改为自动选择并连接\n"
                    "「否」= 仍然按 " + name + " 连接\n"
                    "「取消」= 不连接";
                const int answer = MessageBoxW(window_, widen(message).c_str(), title.c_str(),
                                               MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON1);
                if (answer == IDCANCEL) {
                    set_status("已取消连接。");
                    return false;
                }
                if (answer == IDYES) {
                    selection.codec = "auto";
                    // Keep the control in step with what will actually be used.
                    SendMessageW(codec_, CB_SETCURSEL, 0, 0);
                    set_status("已改为自动选择编码。");
                }
            }
        } catch (const std::exception& error) {
            set_status(error.what(), true);
            return false;
        }
        return true;
    }

#if REMOE_ENABLE_PAIRED_DIRECT
    void begin_direct_connect() {
        // Wipe temporary plaintext; the direct session worker owns its own PSK copy.
        struct KeyText {
            std::array<wchar_t, kDirectClientKeyCharacters + 2> buffer{};
            ~KeyText() { SecureZeroMemory(buffer.data(), sizeof(buffer)); }
        };
        try {
            ClientLaunchSelection selection;
            {
                KeyText text;
                const int length = GetWindowTextW(direct_key_, text.buffer.data(),
                                                 static_cast<int>(text.buffer.size()));
                selection.direct_target = DirectClientTarget::endpoint(
                    narrow(control_text(direct_address_)), narrow(control_text(direct_port_)));
                if (!selection.direct_target) {
                    set_status("请填写有效的主机 IP 或域名，以及 1–65535 的端口。", true);
                    return;
                }
                if (length != static_cast<int>(kDirectClientKeyCharacters) ||
                    !selection.direct_target->set_key({text.buffer.data(), kDirectClientKeyCharacters})) {
                    set_status("认证密钥必须是 64 个十六进制字符（0–9、A–F）。", true);
                    return;
                }
            }
            if (!read_stream_selection(selection)) return;
            if (checked(remember_direct_)) {
                const auto& target = *selection.direct_target;
                DirectClientProfile profile{target.address, target.port, target.key()};
                struct WipeProfileKey {
                    std::string& key;
                    ~WipeProfileKey() { SecureZeroMemory(key.data(), key.size()); }
                } wipe{profile.key};
                save_direct_client_profile(profile);
                saved_direct_key_loaded_ = true;
            }
            start_remote_session(std::move(selection));
        } catch (...) {
            set_status("无法发起认证直连，请检查输入后重试。", true);
        }
    }
#endif

    void begin_connect() {
        if (task_kind_ != TaskKind::None || session_running_) return;
#if REMOE_ENABLE_PAIRED_DIRECT
        if (direct_mode_) {
            begin_direct_connect();
            return;
        }
#endif
        const int selected = static_cast<int>(SendMessageW(hosts_list_, LB_GETCURSEL, 0, 0));
        if (!identity_ || selected < 0 || static_cast<std::size_t>(selected) >= hosts_.size()) return;
        if (!read_stream_selection(pending_selection_)) return;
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
        // Owner-drawn list without LBS_HASSTRINGS: the item payload is unused, the
        // row is rendered from hosts_ in draw_host_row().
        for (std::size_t index = 0; index < hosts_.size(); ++index) {
            SendMessageW(hosts_list_, LB_ADDSTRING, 0, 0);
        }
        if (!hosts_.empty()) SendMessageW(hosts_list_, LB_SETCURSEL, 0, 0);
        update_empty_hint();
    }

    void start_remote_session(ClientLaunchSelection selection) {
        remember_video_settings({selection.fps, selection.bitrate_mbps, selection.scale_percent,
                                 selection.fixed_quality, selection.quality, selection.audio_bitrate_kbps});
        SendMessageW(receive_audio_, BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(files_, BM_SETCHECK, BST_UNCHECKED, 0);
#if REMOE_ENABLE_PAIRED_DIRECT
        const bool direct = selection.direct_target != nullptr;
#endif
        session_task_ = std::async(std::launch::async,
            [callback = start_session_, selection = std::move(selection)]() mutable {
#if REMOE_ENABLE_PAIRED_DIRECT
                if (selection.direct_target) {
                    try {
                        callback(selection);
                        selection.direct_target.reset();
                        return std::string{};
                    } catch (const ClientSessionError& error) {
                        selection.direct_target.reset();
                        return std::string(error.what());
                    } catch (...) {
                        selection.direct_target.reset();
                        return std::string("直连会话异常结束，请查看本机客户端日志。");
                    }
                }
#endif
                try {
                    callback(selection);
                    return std::string{};
                } catch (const std::exception& error) {
                    return std::string(error.what());
                }
            });
        session_running_ = true;
#if REMOE_ENABLE_PAIRED_DIRECT
        if (direct) set_status("正在认证直连；播放窗口打开后，关闭该窗口即可断开。");
        else
#endif
        set_status("远程会话已在最大化窗口中启动；关闭播放窗口即可断开。");
        update_controls();
    }

    void finish_remote_session() {
        const std::string error = session_task_.get();
        session_running_ = false;
        if (error.empty()) set_status("远程会话已断开，可以重新连接。");
        else set_status("远程会话失败：" + error, true);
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
                set_status("登录已失效，请重新使用 passkey 登录：" + result.error, true);
            } else {
                if (result.kind == TaskKind::PollAuthorization) authorization_.reset();
                set_status(result.error, true);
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
                set_status("无法打开系统浏览器，请检查 Windows 默认浏览器设置。", true);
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
            pending_selection_.invite_url = std::move(result.invite);
            start_remote_session(std::move(pending_selection_));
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

    // Owner-drawn row: status dot, host name, state on the right. Rendering from
    // hosts_ (not from the item text) keeps the name and the state independently
    // styled — the old single "name · 在线" string could not be.
    void draw_host_row(const DRAWITEMSTRUCT& draw) {
        if (draw.itemID >= hosts_.size()) return;
        const AccountHost& host = hosts_[draw.itemID];
        const bool selected = (draw.itemState & ODS_SELECTED) != 0;
        RECT row = draw.rcItem;
        const int row_height = row.bottom - row.top;
        const int padding = scale(14);
        const int dot_radius = scale(4);

        FillRect(draw.hDC, &row, selected ? selected_brush_ : row_brush_);

        const int dot_center_y = row.top + row_height / 2;
        RECT dot{row.left + padding, dot_center_y - dot_radius,
                 row.left + padding + dot_radius * 2, dot_center_y + dot_radius};
        HGDIOBJ previous_brush =
            SelectObject(draw.hDC, host.online ? online_brush_ : offline_brush_);
        HGDIOBJ previous_pen = SelectObject(draw.hDC, GetStockObject(NULL_PEN));
        Ellipse(draw.hDC, dot.left, dot.top, dot.right, dot.bottom);
        SelectObject(draw.hDC, previous_pen);
        SelectObject(draw.hDC, previous_brush);

        SetBkMode(draw.hDC, TRANSPARENT);
        HGDIOBJ previous_font = SelectObject(draw.hDC, font_);

        const std::wstring state = host.online ? L"在线" : L"离线";
        SetTextColor(draw.hDC, host.online ? kRowOnline : kRowOffline);
        RECT state_rect{row.left, row.top, row.right - padding, row.bottom};
        DrawTextW(draw.hDC, state.c_str(), -1, &state_rect,
                  DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

        SetTextColor(draw.hDC, kTextPrimary);
        RECT name_rect{row.left + padding + dot_radius * 2 + scale(10), row.top,
                       row.right - padding - scale(52), row.bottom};
        const std::wstring name = widen(host.name);
        DrawTextW(draw.hDC, name.c_str(), -1, &name_rect,
                  DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

        if (selected && (draw.itemState & ODS_FOCUS) != 0) {
            RECT focus = row;
            InflateRect(&focus, -1, -1);
            DrawFocusRect(draw.hDC, &focus);
        }
        SelectObject(draw.hDC, previous_font);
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
            create_fonts();
            create_brushes();
            EnumChildWindows(window_, [](HWND child, LPARAM font) -> BOOL {
                SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
                return TRUE;
            }, reinterpret_cast<LPARAM>(font_));
            SendMessageW(title_, WM_SETFONT, reinterpret_cast<WPARAM>(title_font_), TRUE);
#if REMOE_ENABLE_PAIRED_DIRECT
            SendMessageW(direct_title_, WM_SETFONT, reinterpret_cast<WPARAM>(title_font_), TRUE);
#endif
            InvalidateRect(window_, nullptr, TRUE);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            auto dc = reinterpret_cast<HDC>(wparam);
            auto control = reinterpret_cast<HWND>(lparam);
            SetBkMode(dc, TRANSPARENT);
            if (control == status_) SetTextColor(dc, status_error_ ? kTextError : kTextPrimary);
            else if (control == empty_hint_) SetTextColor(dc, kTextSecondary);
            else if (control == title_) SetTextColor(dc, kTextPrimary);
            else SetTextColor(dc, kTextSecondary);
            return reinterpret_cast<LRESULT>(window_brush_);
        }
        case WM_CTLCOLORLISTBOX:
            return reinterpret_cast<LRESULT>(row_brush_);
        case WM_MEASUREITEM: {
            auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
            if (measure && measure->CtlID == static_cast<UINT>(kHostList)) {
                measure->itemHeight = static_cast<UINT>(scale(kRowHeight));
                return TRUE;
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        }
        case WM_DRAWITEM: {
            auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (draw && draw->CtlID == static_cast<UINT>(kHostList)) {
                draw_host_row(*draw);
                return TRUE;
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        }
        case WM_TIMER:
            if (task_kind_ != TaskKind::None && task_.valid() &&
                task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                finish_task();
            } else if (session_running_ && session_task_.valid() &&
                       session_task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                finish_remote_session();
            } else if (task_kind_ == TaskKind::None && authorization_ &&
#if REMOE_ENABLE_PAIRED_DIRECT
                        !direct_mode_ &&
#endif
                       std::chrono::steady_clock::now() >= next_poll_) {
                begin_poll();
            }
            return 0;
        case WM_COMMAND:
#if REMOE_ENABLE_PAIRED_DIRECT
            if (HIWORD(wparam) == EN_CHANGE) {
                const auto control = LOWORD(wparam);
                if (saved_direct_key_loaded_ && (control == kDirectAddressEdit ||
                    control == kDirectPortEdit || control == kDirectKeyEdit)) {
                    // A remembered profile does not give consent to save a different key or endpoint.
                    SendMessageW(remember_direct_, BM_SETCHECK, BST_UNCHECKED, 0);
                    if (control == kDirectKeyEdit) saved_direct_key_loaded_ = false;
                    else clear_direct_key_control(); // Do not reuse an autofilled PSK at a new endpoint.
                }
            }
#endif
            if (HIWORD(wparam) == LBN_SELCHANGE && LOWORD(wparam) == kHostList) update_controls();
            else if (HIWORD(wparam) == BN_CLICKED) {
                switch (LOWORD(wparam)) {
                case kLoginButton: begin_login(); break;
                case kRefreshButton: begin_refresh(); break;
                case kConnectButton: begin_connect(); break;
                case kLogoutButton: begin_logout(); break;
                case kFixedQualityCheck:
                case kReceiveAudioCheck: update_controls(); break;
#if REMOE_ENABLE_PAIRED_DIRECT
                case kDirectModeCheck: change_connection_mode(); break;
                case kForgetDirect: forget_direct_key(true); break;
                case kRememberDirect:
                    if (!checked(remember_direct_)) forget_direct_key(false);
                    break;
#endif
                }
            }
            return 0;
        case WM_CLOSE:
            try { remember_video_settings(read_video_controls(false)); } catch (...) {}
#if REMOE_ENABLE_PAIRED_DIRECT
            clear_direct_key_control();
#endif
            // ★ Closing is never blocked. It used to be refused while a session ran, on the
            // assumption that the session would always end on its own — but a session that
            // waits forever then traps the window with it (the user's only way out was the
            // task manager). The stream-header wait is bounded now, so the worker thread
            // always finishes; show() waits for it after the message loop, at most that long.
            if (session_running_) set_status("正在结束远程会话，窗口关闭后进程最多再等 15 秒…");
            DestroyWindow(window_);
            return 0;
        case WM_DESTROY:
            KillTimer(window_, 1);
            if (font_owned_) {
                if (font_) DeleteObject(font_);
                if (title_font_ && title_font_ != font_) DeleteObject(title_font_);
            }
            font_ = nullptr;
            title_font_ = nullptr;
            font_owned_ = false;
            destroy_brushes();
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
    HWND empty_hint_ = nullptr;
    HWND refresh_ = nullptr;
    HWND connect_ = nullptr;
    HWND logout_ = nullptr;
    HWND fps_ = nullptr;
    HWND bitrate_ = nullptr;
    HWND scale_ = nullptr;
    HWND fixed_quality_ = nullptr;
    HWND quality_ = nullptr;
    HWND receive_audio_ = nullptr;
    HWND audio_bitrate_ = nullptr;
    HWND weak_network_ = nullptr;
    HWND files_ = nullptr;
    VideoPreferences video_preferences_;
    HWND status_ = nullptr;
    HWND title_ = nullptr;
    HWND codec_ = nullptr;
#if REMOE_ENABLE_PAIRED_DIRECT
    HWND account_server_label_ = nullptr;
    HWND direct_mode_check_ = nullptr;
    HWND direct_title_ = nullptr;
    HWND direct_address_ = nullptr;
    HWND direct_port_ = nullptr;
    HWND direct_key_ = nullptr;
    HWND remember_direct_ = nullptr;
    HWND forget_direct_ = nullptr;
    bool saved_direct_key_loaded_ = false;
    std::array<HWND, 4> direct_labels_{};
    bool direct_mode_ = false;
#endif
    // ★ This machine's decodable codecs, probed once when the launcher opens. Empty means the
    // probe could not run at all — then nothing is annotated and nothing is blocked, because
    // "available" is the safe default (see probe_local_codecs).
    std::vector<DecoderSupport> local_codecs_;
    HFONT font_ = nullptr;
    HFONT title_font_ = nullptr;
    bool font_owned_ = false;
    HBRUSH window_brush_ = nullptr;
    HBRUSH row_brush_ = nullptr;
    HBRUSH selected_brush_ = nullptr;
    HBRUSH online_brush_ = nullptr;
    HBRUSH offline_brush_ = nullptr;
    bool status_error_ = false;
    UINT dpi_ = 96;
    TaskKind task_kind_ = TaskKind::None;
    std::future<TaskResult> task_;
    std::future<std::string> session_task_;
    std::function<void(const ClientLaunchSelection&)> start_session_;
    std::string initial_codec_ = "auto";
    bool session_running_ = false;
    std::optional<ClientIdentity> identity_;
    std::optional<DeviceAuthorization> authorization_;
    std::chrono::steady_clock::time_point next_poll_{};
    std::string server_origin_;
    std::string access_token_;
    std::vector<AccountHost> hosts_;
    ClientLaunchSelection pending_selection_;
};

}  // namespace

void show_client_launcher(std::function<void(const ClientLaunchSelection&)> start_session,
                          std::string initial_codec) {
    LauncherWindow(std::move(start_session), std::move(initial_codec)).show();
}

}  // namespace remoe
