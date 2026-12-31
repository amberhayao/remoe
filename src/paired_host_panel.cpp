#include "paired_host_panel_model.h"
#include "paired_host_panel.h"

#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <iphlpapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ws2_32.lib")

namespace remoe {
namespace {

namespace model = host_panel_model;

constexpr int kWidth = 584;
constexpr int kSetupHeight = 576;
constexpr int kConfirmHeight = 420;
constexpr int kHeaderHeight = 78;
constexpr int kMargin = 24;
constexpr DWORD kDialogStyle = DS_MODALFRAME | DS_CENTER | WS_CAPTION | WS_SYSMENU;
constexpr int kManaged = 110;
constexpr int kInvite = 111;
constexpr int kDirect = 112;
constexpr int kModeHint = 113;
constexpr int kSite = 114;
constexpr int kSiteLabel = 115;
constexpr int kSiteHint = 116;
constexpr int kBind = 120;
constexpr int kBindLabel = 121;
constexpr int kPort = 122;
constexpr int kPortLabel = 123;
constexpr int kKey = 124;
constexpr int kKeyLabel = 125;
constexpr int kGenerate = 126;
constexpr int kReveal = 127;
constexpr int kAudio = 130;
constexpr int kFiles = 131;
constexpr int kStatus = 132;
constexpr int kAutoDisplay = 140;
constexpr int kInitialDisplay = 141;
constexpr int kPhysicalLabel = 142;
constexpr int kPhysical = 143;
constexpr int kRefreshPhysical = 144;

constexpr std::array kSiteControls{kSite, kSiteLabel, kSiteHint};
constexpr std::array kDirectControls{kBind, kBindLabel, kPort, kPortLabel, kKey, kKeyLabel, kGenerate, kReveal};

struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() { if (previous) SetThreadDpiAwarenessContext(previous); }
};

INT_PTR run_dialog(HWND owner, DLGPROC proc, LPARAM state) {
    // DialogBox supplies keyboard navigation, modality and system close behavior.
    // Controls are created after initialization so we can size them for the current monitor.
    struct alignas(DWORD) EmptyDialog {
        DLGTEMPLATE header;
        WORD no_menu;
        WORD default_class;
        WCHAR empty_title;
    };
    static_assert(offsetof(EmptyDialog, no_menu) == sizeof(DLGTEMPLATE));
    const EmptyDialog dialog{{kDialogStyle, 0, 0, 0, 0, 286, 180}, 0, 0, L'\0'};
    return DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &dialog.header, owner, proc, state);
}

enum class Look { Normal, Heading, Subheading, Title, HeaderHint, Secondary, Status };

struct Widget {
    HWND handle;
    int x, y, width, height;
    Look look;
};

class Surface {
public:
    explicit Surface(int height) : height_(height) {}
    ~Surface() {
        for (auto font : fonts_) if (font) DeleteObject(font);
        if (background_) DeleteObject(background_);
        if (header_) DeleteObject(header_);
    }
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    void init(HWND dialog, const wchar_t* caption, const wchar_t* title, const wchar_t* subtitle) {
        dialog_ = dialog;
        SetWindowTextW(dialog, caption);
        // The layout below owns scaling and uses the suggested monitor on DPI changes.
        SetDialogDpiChangeBehavior(dialog, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
        background_ = CreateSolidBrush(RGB(248, 250, 253));
        header_ = CreateSolidBrush(RGB(25, 55, 85));
        label(0, title, kMargin, 11, 536, 33, Look::Title);
        label(0, subtitle, kMargin, 49, 536, 22, Look::HeaderHint);
    }

    HWND add(const wchar_t* kind, const wchar_t* text, int id, DWORD style,
             int x, int y, int width, int height, Look look = Look::Normal, DWORD ex = 0) {
        auto control = CreateWindowExW(ex, kind, text, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, dialog_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        if (!control) throw std::runtime_error("host panel control creation failed");
        widgets_.push_back({control, x, y, width, height, look});
        return control;
    }

    void label(int id, const wchar_t* text, int x, int y, int width, int height,
               Look look = Look::Normal, DWORD style = SS_NOPREFIX) {
        add(L"STATIC", text, id, style, x, y, width, height, look);
    }

    HWND edit(int id, const wchar_t* value, const wchar_t* example, std::size_t limit,
              int x, int y, int width, DWORD style = 0) {
        auto edit = add(L"EDIT", value, id, WS_TABSTOP | ES_AUTOHSCROLL | style,
                        x, y, width, 27, Look::Normal, WS_EX_CLIENTEDGE);
        // One surplus character ensures a truncated oversized input cannot become valid.
        SendMessageW(edit, EM_SETLIMITTEXT, limit + 1, 0);
        if (example) SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(example));
        return edit;
    }

    void button(int id, const wchar_t* text, DWORD style, int x, int y, int width, int height = 28) {
        add(L"BUTTON", text, id, style, x, y, width, height);
    }

    HWND get(int id) const { return GetDlgItem(dialog_, id); }
    void text(int id, const wchar_t* value) const { SetWindowTextW(get(id), value); }
    bool checked(int id) const { return IsDlgButtonChecked(dialog_, id) == BST_CHECKED; }
    HWND dialog() const { return dialog_; }

    void layout(UINT dpi, const RECT* suggested = nullptr) {
        if (!dpi) dpi = USER_DEFAULT_SCREEN_DPI;
        const auto monitor = suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST) :
                                         MonitorFromWindow(dialog_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO area{};
        area.cbSize = sizeof(area);
        if (!GetMonitorInfoW(monitor, &area)) SystemParametersInfoW(SPI_GETWORKAREA, 0, &area.rcWork, 0);
        RECT frame{};
        const auto style = static_cast<DWORD>(GetWindowLongPtrW(dialog_, GWL_STYLE));
        const auto ex_style = static_cast<DWORD>(GetWindowLongPtrW(dialog_, GWL_EXSTYLE));
        AdjustWindowRectExForDpi(&frame, style, FALSE, ex_style, dpi);
        const int border_w = static_cast<int>(frame.right - frame.left);
        const int border_h = static_cast<int>(frame.bottom - frame.top);
        const int work_w = static_cast<int>(area.rcWork.right - area.rcWork.left);
        const int work_h = static_cast<int>(area.rcWork.bottom - area.rcWork.top);
        const auto fit = std::min({static_cast<int>(dpi),
            (work_w - border_w - 8) * USER_DEFAULT_SCREEN_DPI / kWidth,
            (work_h - border_h - 8) * USER_DEFAULT_SCREEN_DPI / height_});
        dpi_ = fit > 0 ? fit : static_cast<int>(dpi);
        const int width = px(kWidth) + border_w;
        const int height = px(height_) + border_h;
        const int left = static_cast<int>(area.rcWork.left);
        const int top = static_cast<int>(area.rcWork.top);
        const int x = suggested ? std::clamp(static_cast<int>(suggested->left), left, left + std::max(0, work_w - width))
                                : left + std::max(0, (work_w - width) / 2);
        const int y = suggested ? std::clamp(static_cast<int>(suggested->top), top, top + std::max(0, work_h - height))
                                : top + std::max(0, (work_h - height) / 2);
        SetWindowPos(dialog_, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);

        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof(contrast);
        high_contrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, contrast.cbSize, &contrast, 0) &&
                         (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;

        const std::array<HFONT, 3> new_fonts{make_font(15, FW_NORMAL), make_font(15, FW_BOLD), make_font(25, FW_BOLD)};
        for (const auto& item : widgets_) {
            const int font_index = item.look == Look::Title ? 2 :
                                   (item.look == Look::Heading || item.look == Look::Subheading) ? 1 : 0;
            auto font = new_fonts[static_cast<std::size_t>(font_index)];
            if (!font) font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            SendMessageW(item.handle, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
            SetWindowPos(item.handle, nullptr, px(item.x), px(item.y), px(item.width), px(item.height),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        for (auto font : fonts_) if (font) DeleteObject(font);
        fonts_ = new_fonts;
        InvalidateRect(dialog_, nullptr, TRUE);
    }

    INT_PTR common(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
            case WM_DPICHANGED:
                layout(HIWORD(wparam), reinterpret_cast<const RECT*>(lparam));
                return TRUE;
            case WM_SETTINGCHANGE:
            case WM_SYSCOLORCHANGE: {
                RECT position{};
                GetWindowRect(dialog_, &position);
                layout(GetDpiForWindow(dialog_), &position);
                return FALSE;
            }
            case WM_ERASEBKGND: {
                const auto dc = reinterpret_cast<HDC>(wparam);
                RECT rect{};
                GetClientRect(dialog_, &rect);
                FillRect(dc, &rect, background_brush());
                rect.bottom = px(kHeaderHeight);
                FillRect(dc, &rect, header_brush());
                return TRUE;
            }
            case WM_CTLCOLORDLG: return reinterpret_cast<INT_PTR>(background_brush());
            case WM_CTLCOLORSTATIC: {
                const auto control = reinterpret_cast<HWND>(lparam);
                for (const auto& item : widgets_) {
                    if (item.handle != control) continue;
                    const bool top = item.look == Look::Title || item.look == Look::HeaderHint;
                    const auto dc = reinterpret_cast<HDC>(wparam);
                    SetBkMode(dc, TRANSPARENT);
                    COLORREF color = GetSysColor(IsWindowEnabled(control) ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT);
                    if (!high_contrast_ && IsWindowEnabled(control)) {
                        color = top ? RGB(255, 255, 255) : RGB(26, 44, 60);
                        if (item.look == Look::Secondary) color = RGB(67, 87, 107);
                        if (item.look == Look::Status) color = RGB(155, 32, 29);
                    }
                    SetTextColor(dc, color);
                    return reinterpret_cast<INT_PTR>(top ? header_brush() : background_brush());
                }
                return FALSE;
            }
            case WM_CTLCOLORBTN: return reinterpret_cast<INT_PTR>(background_brush());
            default: return FALSE;
        }
    }

private:
    int px(int logical) const { return MulDiv(logical, dpi_, USER_DEFAULT_SCREEN_DPI); }
    HFONT make_font(int height, int weight) const {
        return CreateFontW(-px(height), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    }
    HBRUSH background_brush() const {
        return !high_contrast_ && background_ ? background_ : GetSysColorBrush(COLOR_WINDOW);
    }
    HBRUSH header_brush() const {
        return !high_contrast_ && header_ ? header_ : GetSysColorBrush(COLOR_WINDOW);
    }

    const int height_;
    HWND dialog_ = nullptr;
    int dpi_ = USER_DEFAULT_SCREEN_DPI;
    bool high_contrast_ = false;
    HBRUSH background_ = nullptr;
    HBRUSH header_ = nullptr;
    std::array<HFONT, 3> fonts_{};
    std::vector<Widget> widgets_;
};

template<std::size_t Capacity>
class EditValue {
public:
    explicit EditValue(HWND edit) {
        std::array<wchar_t, Capacity + 1> wide{};
        if (edit) size_ = static_cast<std::size_t>(GetWindowTextW(edit, wide.data(), static_cast<int>(wide.size())));
        for (std::size_t i = 0; i < size_; ++i) {
            chars_[i] = wide[i] <= 0x7f ? static_cast<char>(wide[i]) : '\x7f';
        }
        SecureZeroMemory(wide.data(), sizeof(wide));
    }
    ~EditValue() { SecureZeroMemory(chars_.data(), chars_.size()); }
    EditValue(const EditValue&) = delete;
    EditValue& operator=(const EditValue&) = delete;
    std::string_view view() const { return {chars_.data(), size_}; }

private:
    std::array<char, Capacity> chars_{};
    std::size_t size_ = 0;
};

LRESULT CALLBACK private_key_edit(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                  UINT_PTR id, DWORD_PTR) {
    // Keep platform clipboard shortcuts disabled even if the user reveals the key.
    if (message == WM_COPY || message == WM_CUT || message == WM_PASTE || message == WM_CONTEXTMENU) return 0;
    if (message == WM_CHAR) {
        if (wparam == 3 || wparam == 22 || wparam == 24) return 0; // Ctrl+C/V/X
        if (wparam == 1) { // Ctrl+A
            SendMessageW(edit, EM_SETSEL, 0, -1);
            return 0;
        }
    }
    if (message == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if ((wparam == VK_INSERT && (ctrl || shift)) || (wparam == VK_DELETE && shift) ||
            (ctrl && (wparam == 'C' || wparam == 'V' || wparam == 'X'))) return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, private_key_edit, id);
    return DefSubclassProc(edit, message, wparam, lparam);
}

bool local_unicast_assigned(const model::IpLiteral& ip) {
    if (model::standard_loopback(ip)) return true;
    MIB_UNICASTIPADDRESS_TABLE* raw = nullptr;
    if (GetUnicastIpAddressTable(static_cast<ADDRESS_FAMILY>(ip.family), &raw) != NO_ERROR || !raw) return false;
    const std::unique_ptr<MIB_UNICASTIPADDRESS_TABLE, decltype(&FreeMibTable)> table(raw, FreeMibTable);
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto& row = table->Table[i];
        if (row.Address.si_family != ip.family ||
            (row.DadState != IpDadStatePreferred && row.DadState != IpDadStateDeprecated)) continue;
        model::IpLiteral address;
        address.family = row.Address.si_family;
        if (address.family == AF_INET) {
            std::memcpy(address.bytes.data(), &row.Address.Ipv4.sin_addr, 4);
        } else {
            std::copy_n(row.Address.Ipv6.sin6_addr.u.Byte, address.bytes.size(), address.bytes.begin());
        }
        if (address == ip && model::ipv4_host_on_prefix(ip, row.OnLinkPrefixLength)) return true;
    }
    return false;
}

class Confirmation {
public:
    Confirmation(const model::LaunchInput& input, std::wstring_view physical_label)
        : input_(input), display_text_(model::display_summary(input.choose_initial_display, physical_label)) {}
    bool run(HWND owner) { return run_dialog(owner, proc, reinterpret_cast<LPARAM>(this)) == IDOK; }

private:
    void init(HWND hwnd) {
        surface_.init(hwnd, L"确认本次启动", L"确认本次启动", L"请核对连接用途和授权范围；返回不会启动主机。");
        const bool direct = input_.connection == PanelConnection::Direct;
        const auto mode = direct ? L"认证直连" : input_.connection == PanelConnection::Managed ? L"账号配对（本次运行）" : L"临时邀请";
        const std::wstring mode_text = std::wstring(L"连接方式：") + mode;
        surface_.label(0, mode_text.c_str(), kMargin, 92, 536, 24, Look::Heading);
        std::wstring endpoint;
        if (direct) {
            endpoint = L"本机绑定：";
            endpoint.append(input_.bind_address.begin(), input_.bind_address.end());
            endpoint += L"　端口：";
            endpoint.append(input_.port.begin(), input_.port.end());
            endpoint += L"（不显示密钥）";
        } else {
            endpoint = L"手填信令站点：";
            endpoint.append(input_.signaling_url.begin(), input_.signaling_url.end());
        }
        surface_.label(0, endpoint.c_str(), kMargin, 119, 536, 73);
        surface_.label(0, display_text_.c_str(), kMargin, 196, 536, 38, Look::Heading);
        const std::wstring permissions = std::wstring(L"本次授权　声音：") + (input_.audio ? L"开启" : L"关闭") +
                                         L"　文件收发：" + (input_.files ? L"开启" : L"关闭");
        surface_.label(0, permissions.c_str(), kMargin, 242, 536, 24, Look::Heading);
        std::wstring risk;
        if (input_.audio) risk += L"开启声音会向对方传输本机正在播放的声音，可能泄露私人内容。\n";
        if (input_.files) risk += L"开启后，两端复制的文件会自动同步；独立下载由本机选择文件。\n";
        if (direct) risk += L"只把密钥交给信任的人；能访问绑定地址的设备均可尝试连接。";
        else if (input_.connection == PanelConnection::Managed) risk += L"新建临时绑定，不读取或覆盖原凭据；退出后账号设备列表可能保留离线记录。";
        else risk += L"只把临时邀请交给信任的人。";
        surface_.label(0, risk.c_str(), kMargin, 268, 536, 75, Look::Normal);
        surface_.label(0, L"不会覆盖已有服务或机器身份；连接接管由「我的电脑」及信令策略控制。",
                       kMargin, 343, 536, 30, Look::Secondary);
        surface_.button(IDCANCEL, L"返回检查(&B)", WS_TABSTOP | BS_DEFPUSHBUTTON, 326, 380, 106);
        surface_.button(IDOK, L"确认并启动(&S)", WS_TABSTOP | BS_PUSHBUTTON, 443, 380, 117);
        SendMessageW(hwnd, DM_SETDEFID, IDCANCEL, 0);
        surface_.layout(GetDpiForWindow(hwnd));
        SetFocus(surface_.get(IDCANCEL));
    }

    static INT_PTR CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto self = reinterpret_cast<Confirmation*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        try {
            if (message == WM_INITDIALOG) {
                self = reinterpret_cast<Confirmation*>(lparam);
                SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
                self->init(hwnd);
                return FALSE; // We set focus to the safe default.
            }
            if (!self) return FALSE;
            if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
                EndDialog(hwnd, IDCANCEL);
                return TRUE;
            }
            if (message == WM_COMMAND && LOWORD(wparam) == IDOK && HIWORD(wparam) == BN_CLICKED) {
                EndDialog(hwnd, IDOK);
                return TRUE;
            }
            return self->surface_.common(message, wparam, lparam);
        } catch (...) {
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
    }

    const model::LaunchInput& input_;
    const std::wstring display_text_;
    Surface surface_{kConfirmHeight};
};

class Setup {
public:
    Setup(bool audio, bool direct) : audio_supported_(audio), direct_supported_(direct) {}
    std::optional<HostPanelSelection> run() {
        const DpiScope dpi;
        if (run_dialog(GetActiveWindow(), proc, reinterpret_cast<LPARAM>(this)) != IDOK) return std::nullopt;
        return std::move(result_);
    }

private:
    void init(HWND hwnd) {
        surface_.init(hwnd, L"配套主机 · 本次启动", L"主机启动设置", L"本次进程有效，不会覆盖已经运行的服务或写入机器身份。");
        surface_.label(0, L"01　连接方式", kMargin, 89, 536, 22, Look::Heading);
        surface_.button(kManaged, L"账号配对（本次运行）(&M)", WS_GROUP | BS_AUTORADIOBUTTON, 24, 114, 180);
        surface_.button(kInvite, L"临时邀请(&I)", WS_TABSTOP | BS_AUTORADIOBUTTON, 204, 114, 150);
        surface_.button(kDirect, direct_supported_ ? L"认证直连(&D)" : L"认证直连（不可用）",
                        BS_AUTORADIOBUTTON, 384, 114, 176);
        surface_.label(kModeHint, L"", kMargin, 146, 536, 32, Look::Secondary, WS_GROUP | SS_NOPREFIX);
        EnableWindow(surface_.get(kDirect), direct_supported_);

        surface_.label(kSiteLabel, L"信令站点(&U)", 24, 184, 110, 22, Look::Normal, 0);
        surface_.edit(kSite, L"", L"wss://example.test", model::kSiteMaxChars, 138, 179, 422);
        surface_.label(kSiteHint, L"必须手动填写站点，不带路径、查询、片段或凭据。\n仅数字回环地址允许使用 ws，例如 ws://127.0.0.1。",
                       138, 214, 422, 53, Look::Secondary);

        surface_.label(kBindLabel, L"本机绑定(&A)", 24, 184, 110, 22, Look::Normal, 0);
        surface_.edit(kBind, L"0.0.0.0", nullptr, model::kIpMaxChars, 138, 179, 272);
        surface_.label(kPortLabel, L"端口(&P)", 421, 184, 67, 22, Look::Normal, 0);
        surface_.edit(kPort, L"5000", nullptr, 5, 489, 179, 71);
        surface_.label(kKeyLabel, L"共享密钥(&K)", 24, 219, 110, 22, Look::Normal, 0);
        const auto key = surface_.edit(kKey, L"", nullptr, model::kKeyHexChars, 138, 214, 422, ES_PASSWORD);
        if (!SetWindowSubclass(key, private_key_edit, 1, 0)) throw std::runtime_error("host key edit setup failed");
        surface_.button(kGenerate, L"使用系统随机生成(&G)", WS_TABSTOP | BS_PUSHBUTTON, 138, 247, 185);
        surface_.button(kReveal, L"显示密钥(&V)", WS_TABSTOP | BS_AUTOCHECKBOX, 339, 247, 155);

        surface_.label(0, L"02　仅授权本次进程", kMargin, 286, 536, 22, Look::Heading, WS_GROUP | SS_NOPREFIX);
        surface_.button(kAudio, audio_supported_ ? L"传输本机播放的声音(&O)" : L"声音（本构建不支持）",
                        WS_TABSTOP | BS_AUTOCHECKBOX, 24, 313, 262);
        EnableWindow(surface_.get(kAudio), audio_supported_);
        surface_.button(kFiles, L"文件剪贴板和下载(&F)", WS_TABSTOP | BS_AUTOCHECKBOX, 287, 313, 273);

        surface_.label(0, L"03　采集屏幕（仅本次运行）", kMargin, 351, 536, 22, Look::Heading, WS_GROUP | SS_NOPREFIX);
        surface_.button(kAutoDisplay, L"自动选择初始屏幕(&E)", WS_GROUP | WS_TABSTOP | BS_AUTORADIOBUTTON, 24, 376, 246);
        surface_.button(kInitialDisplay, L"选择初始实体屏(&H)", BS_AUTORADIOBUTTON, 287, 376, 273);
        surface_.label(kPhysicalLabel, L"实体屏幕(&T)", kMargin, 412, 110, 22, Look::Normal, WS_GROUP);
        surface_.add(L"COMBOBOX", L"", kPhysical, WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 138, 407, 323, 150);
        surface_.button(kRefreshPhysical, L"刷新(&R)", WS_TABSTOP | BS_PUSHBUTTON, 471, 407, 89);
        surface_.label(0, L"只选择启动时的画面，连接后仍可在远程端切屏。",
                       kMargin, 447, 536, 40, Look::Secondary);

        surface_.label(kStatus, L"", kMargin, 496, 536, 36, Look::Status);
        surface_.button(IDCANCEL, L"取消", WS_GROUP | WS_TABSTOP | BS_PUSHBUTTON, 348, 535, 97);
        surface_.button(IDOK, L"继续核对(&N)", WS_TABSTOP | BS_DEFPUSHBUTTON, 455, 535, 105);
        SendMessageW(hwnd, DM_SETDEFID, IDOK, 0);

        update_mode(model::kInitialConnection);
        update_display_mode(false);
        surface_.layout(GetDpiForWindow(hwnd));
        SetFocus(surface_.get(kInvite));
        ready_ = true;
    }

    void mask_key() {
        CheckDlgButton(surface_.dialog(), kReveal, BST_UNCHECKED);
        set_key_visibility(false);
    }

    void set_key_visibility(bool show) {
        const auto edit = surface_.get(kKey);
        if (!edit) return;
        SendMessageW(edit, EM_SETPASSWORDCHAR, show ? 0 : L'\x25cf', 0);
        InvalidateRect(edit, nullptr, TRUE);
    }

    void clear_key() {
        if (const auto key = surface_.get(kKey)) {
            mask_key();
            SetWindowTextW(key, L"");
            SendMessageW(key, EM_EMPTYUNDOBUFFER, 0, 0);
        }
    }

    void select_radio(int first, int last, int selected) {
        CheckRadioButton(surface_.dialog(), first, last, selected);
        for (int id = first; id <= last; ++id) {
            const auto radio = surface_.get(id);
            const LONG_PTR style = GetWindowLongPtrW(radio, GWL_STYLE);
            SetWindowLongPtrW(radio, GWL_STYLE, id == selected ? style | WS_TABSTOP : style & ~static_cast<LONG_PTR>(WS_TABSTOP));
        }
    }

    void update_mode(PanelConnection mode) {
        connection_ = mode;
        const bool direct = mode == PanelConnection::Direct;
        if (!direct) clear_key();
        const int selected = direct ? kDirect : mode == PanelConnection::Managed ? kManaged : kInvite;
        select_radio(kManaged, kDirect, selected);
        for (const int id : kSiteControls) ShowWindow(surface_.get(id), direct ? SW_HIDE : SW_SHOWNA);
        for (const int id : kDirectControls) ShowWindow(surface_.get(id), direct ? SW_SHOWNA : SW_HIDE);
        surface_.text(kModeHint, direct ? L"0.0.0.0 监听所有 IPv4 接口；密钥为 64 个十六进制字符。" :
            mode == PanelConnection::Managed ? L"新建本次临时绑定，不读取或覆盖原凭据。" :
            L"生成本次临时邀请，不使用机器身份。接管由「我的电脑」及信令策略控制。");
        surface_.text(kStatus, L"");
    }

    const PhysicalTarget* selected_physical_target() const {
        if (!choose_initial_display_) return nullptr;
        const auto row = SendMessageW(surface_.get(kPhysical), CB_GETCURSEL, 0, 0);
        if (row < 0 || static_cast<std::size_t>(row) >= physical_targets_.size()) return nullptr;
        const auto& target = physical_targets_[static_cast<std::size_t>(row)];
        return model::find_physical_target(physical_targets_, target.path) ? &target : nullptr;
    }

    void refresh_physical_targets(bool keep_selection) {
        std::wstring previous_path;
        if (const auto* target = keep_selection ? selected_physical_target() : nullptr) previous_path = target->path;
        const auto combo = surface_.get(kPhysical);
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        physical_targets_ = list_physical_targets();
        for (std::size_t i = 0; i < physical_targets_.size(); ++i) {
            // Only friendly labels enter controls; item order maps to private in-memory targets.
            const auto row = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(physical_targets_[i].label.c_str()));
            if (row != static_cast<LRESULT>(i)) {
                SendMessageW(combo, CB_RESETCONTENT, 0, 0);
                physical_targets_.clear();
                EnableWindow(combo, FALSE);
                surface_.text(kStatus, L"未能加载实体屏列表，请刷新重试。");
                return;
            }
        }
        EnableWindow(combo, !physical_targets_.empty());
        if (const auto row = model::find_physical_target(physical_targets_, previous_path)) {
            SendMessageW(combo, CB_SETCURSEL, *row, 0);
        } else {
            SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        }
        surface_.text(kStatus, physical_targets_.empty() ? L"没有可选的实体屏，可刷新或手动切回自动。" :
            !previous_path.empty() && !selected_physical_target() ? L"上一次选择的实体屏已不可用，请重新选择。" : L"");
    }

    void update_display_mode(bool manual) {
        const bool changed = choose_initial_display_ != manual;
        choose_initial_display_ = manual;
        select_radio(kAutoDisplay, kInitialDisplay, manual ? kInitialDisplay : kAutoDisplay);
        EnableWindow(surface_.get(kPhysicalLabel), manual);
        EnableWindow(surface_.get(kRefreshPhysical), manual);
        if (manual) {
            if (changed) refresh_physical_targets(false); // Do not enumerate on the default startup path.
        } else {
            const auto combo = surface_.get(kPhysical);
            SendMessageW(combo, CB_RESETCONTENT, 0, 0);
            EnableWindow(combo, FALSE);
            physical_targets_.clear();
            surface_.text(kStatus, L"");
        }
    }

    void generate_key() {
        std::array<unsigned char, model::kKeyBytes> bytes{};
        const auto status = BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                           BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (status != 0) {
            SecureZeroMemory(bytes.data(), bytes.size());
            surface_.text(kStatus, L"系统未能生成密钥；原有输入未改变。请重试或手动输入。");
            return;
        }
        constexpr wchar_t hex[] = L"0123456789abcdef";
        std::array<wchar_t, model::kKeyHexChars + 1> text{};
        for (std::size_t i = 0; i != bytes.size(); ++i) {
            text[2 * i] = hex[bytes[i] >> 4];
            text[2 * i + 1] = hex[bytes[i] & 15];
        }
        SecureZeroMemory(bytes.data(), bytes.size());
        mask_key();
        const auto edit = surface_.get(kKey);
        const auto entered = SetWindowTextW(edit, text.data());
        SecureZeroMemory(text.data(), sizeof(text));
        SendMessageW(edit, EM_EMPTYUNDOBUFFER, 0, 0);
        surface_.text(kStatus, entered ? L"" : L"未能填入系统生成的密钥，请重试。");
    }

    void issue(int control, const wchar_t* explanation) {
        surface_.text(kStatus, explanation);
        SetFocus(surface_.get(control));
    }

    int physical_choice_control() const {
        return physical_targets_.empty() ? kRefreshPhysical : kPhysical;
    }

    bool physical_target_available(std::wstring_view path) {
        if (path.empty() || resolve_physical_target(path)) return true;
        refresh_physical_targets(false);
        issue(physical_choice_control(), L"选定的实体屏已不可用，未启动。请重新选择，或手动切回自动。");
        return false;
    }

    void proceed() {
        const bool direct = connection_ == PanelConnection::Direct;
        const EditValue<model::kSiteMaxChars + 1> site(!direct ? surface_.get(kSite) : nullptr);
        const EditValue<model::kIpMaxChars + 1> bind(direct ? surface_.get(kBind) : nullptr);
        const EditValue<6> port(direct ? surface_.get(kPort) : nullptr);
        const EditValue<model::kKeyHexChars + 1> key(direct ? surface_.get(kKey) : nullptr);
        // Take an owned snapshot before entering the modal confirmation loop.
        const auto* target = selected_physical_target();
        const std::wstring physical_path = target ? target->path : std::wstring{};
        const std::wstring physical_label = target ? target->label : std::wstring{};
        const model::LaunchInput input{connection_, site.view(), bind.view(), port.view(), key.view(),
                                       surface_.checked(kAudio), surface_.checked(kFiles), choose_initial_display_, physical_path};
        const auto checked = model::validate_launch(input, audio_supported_, direct_supported_);
        switch (checked.issue) {
            case model::PanelIssue::None: break;
            case model::PanelIssue::Connection: issue(kInvite, L"这项连接方式当前不可用，请选择其他方式。"); return;
            case model::PanelIssue::AudioUnavailable: issue(kFiles, L"本构建未包含声音传输，请关闭本次声音权限。"); return;
            case model::PanelIssue::SignalingSite: issue(kSite, L"请输入有效的 wss 站点；仅数字回环允许 ws，不得包含路径、查询、片段或凭据。"); return;
            case model::PanelIssue::BindLiteral: issue(kBind, L"请输入本机数字 IP，或用 0.0.0.0 / :: 监听该协议的所有接口。"); return;
            case model::PanelIssue::Port: issue(kPort, L"端口须为 1 至 65535 的整数。"); return;
            case model::PanelIssue::Key: issue(kKey, L"请输入双方一致的 64 个十六进制字符，或点击使用系统随机生成。"); return;
            case model::PanelIssue::PhysicalTarget:
                issue(physical_choice_control(), L"请选择初始实体屏；若列表为空，请刷新或手动切回自动。"); return;
        }
        if (checked.bind && !model::any_interface(*checked.bind) && !local_unicast_assigned(*checked.bind)) {
            issue(kBind, L"这个地址不是 Windows 当前已分配的单播地址，请使用本机地址或 127.0.0.1。");
            return;
        }
        if (!physical_target_available(physical_path)) return;
        mask_key();
        surface_.text(kStatus, L"");
        auto summary = input;
        summary.key = {};
        summary.physical_target = {};
        Confirmation confirmation(summary, physical_label);
        if (!confirmation.run(surface_.dialog())) return;
        if (!physical_target_available(physical_path)) return;

        result_ = model::confirmed_selection(input, checked);
        clear_key();
        EndDialog(surface_.dialog(), IDOK);
    }

    void cancel() {
        clear_key();
        EndDialog(surface_.dialog(), IDCANCEL);
    }

    INT_PTR dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_CLOSE) { cancel(); return TRUE; }
        if (message == WM_COMMAND) {
            const auto id = LOWORD(wparam);
            const auto code = HIWORD(wparam);
            if (id == IDCANCEL) { cancel(); return TRUE; }
            if (!ready_) return FALSE;
            if (code == EN_CHANGE && (id == kSite || id == kBind || id == kPort || id == kKey)) {
                surface_.text(kStatus, L"");
                return FALSE;
            }
            if (id == kPhysical && code == CBN_SELCHANGE) {
                surface_.text(kStatus, L"");
                return TRUE;
            }
            if (code == BN_CLICKED) {
                switch (id) {
                    case IDOK: proceed(); return TRUE;
                    case kManaged: update_mode(PanelConnection::Managed); return TRUE;
                    case kInvite: update_mode(PanelConnection::Invite); return TRUE;
                    case kDirect: if (direct_supported_) update_mode(PanelConnection::Direct); return TRUE;
                    case kAutoDisplay: update_display_mode(false); return TRUE;
                    case kInitialDisplay: update_display_mode(true); return TRUE;
                    case kRefreshPhysical: if (choose_initial_display_) refresh_physical_targets(true); return TRUE;
                    case kGenerate: if (connection_ == PanelConnection::Direct) generate_key(); return TRUE;
                    case kReveal: if (connection_ == PanelConnection::Direct) set_key_visibility(surface_.checked(kReveal)); return TRUE;
                }
            }
        }
        return surface_.common(message, wparam, lparam);
    }

    static INT_PTR CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto self = reinterpret_cast<Setup*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        try {
            if (message == WM_INITDIALOG) {
                self = reinterpret_cast<Setup*>(lparam);
                SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
                self->init(hwnd);
                return FALSE; // Initial focus is on the default radio choice.
            }
            return self ? self->dispatch(message, wparam, lparam) : FALSE;
        } catch (...) {
            if (self) self->cancel();
            else EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
    }

    Surface surface_{kSetupHeight};
    const bool audio_supported_;
    const bool direct_supported_;
    bool ready_ = false;
    bool choose_initial_display_ = false;
    PanelConnection connection_ = model::kInitialConnection;
    std::vector<PhysicalTarget> physical_targets_;
    std::optional<HostPanelSelection> result_;
};

} // namespace

std::optional<HostPanelSelection> show_host_panel(bool audio_supported, bool direct_supported) {
    return Setup(audio_supported, direct_supported).run();
}

} // namespace remoe
