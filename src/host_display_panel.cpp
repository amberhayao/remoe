#include "host_display_panel.h"
#include "resource.h"

#include <utility>

namespace remoe {
namespace {

class HostDisplayPanel {
public:
    HostDisplayPanel(std::optional<std::uint32_t> initial_display, bool manage_vdd,
                     const std::wstring& vdd_device, bool clipboard_history)
        : initial_display_(initial_display), vdd_device_(vdd_device),
          initial_history_(clipboard_history), initial_mode_(manage_vdd ? IDC_HOST_DISPLAY_VIRTUAL
              : initial_display ? IDC_HOST_DISPLAY_FIXED : IDC_HOST_DISPLAY_AUTO) {}

    std::optional<HostDisplaySelection> show() {
        const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_HOST_DISPLAY_PANEL),
                                            nullptr, dialog_proc, reinterpret_cast<LPARAM>(this));
        if (result == -1) throw std::runtime_error("Could not open the Host startup settings dialog");
        if (result != IDOK) return std::nullopt;
        return std::move(selection_);
    }

private:
    static INT_PTR CALLBACK dialog_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<HostDisplayPanel*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (message == WM_INITDIALOG) {
            self = reinterpret_cast<HostDisplayPanel*>(lparam);
            SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
            self->dialog_ = dialog;
        }
        if (!self) return FALSE;
        try {
            return self->handle(message, wparam);
        } catch (const std::exception&) {
            self->show_error(L"无法读取显示器列表或应用启动设置，请刷新后重试。");
            return TRUE;
        }
    }

    void show_error(const wchar_t* message) const noexcept {
        MessageBoxW(dialog_, message, L"remoe 主机 - 启动设置", MB_OK | MB_ICONWARNING);
    }

    [[nodiscard]] HostDisplayMode mode() const noexcept {
        if (IsDlgButtonChecked(dialog_, IDC_HOST_DISPLAY_FIXED) == BST_CHECKED) return HostDisplayMode::FixedPhysical;
        if (IsDlgButtonChecked(dialog_, IDC_HOST_DISPLAY_VIRTUAL) == BST_CHECKED) return HostDisplayMode::ManageVirtual;
        return HostDisplayMode::Automatic;
    }

    [[nodiscard]] std::wstring selected_path() const {
        const auto row = SendDlgItemMessageW(dialog_, IDC_HOST_DISPLAY_LIST, CB_GETCURSEL, 0, 0);
        if (row < 0 || static_cast<std::size_t>(row) >= displays_.size()) return {};
        return displays_[static_cast<std::size_t>(row)].monitor_path;
    }

    void refresh_displays(std::optional<std::uint32_t> initial = std::nullopt) {
        const auto previous = selected_path();
        displays_ = enumerate_physical_displays();
        SendDlgItemMessageW(dialog_, IDC_HOST_DISPLAY_LIST, CB_RESETCONTENT, 0, 0);
        for (const auto& display : displays_) {
            const auto label = display.friendly_name.empty() ? display.source_name
                : display.friendly_name + L" (" + display.source_name + L")";
            if (SendDlgItemMessageW(dialog_, IDC_HOST_DISPLAY_LIST, CB_ADDSTRING, 0,
                                   reinterpret_cast<LPARAM>(label.c_str())) < 0) {
                SendDlgItemMessageW(dialog_, IDC_HOST_DISPLAY_LIST, CB_RESETCONTENT, 0, 0);
                displays_.clear();
                throw std::runtime_error("Could not load the physical display list");
            }
        }
        const auto row = initial ? initial : host_display_index(displays_, previous);
        if (row && *row < displays_.size()) SendDlgItemMessageW(dialog_, IDC_HOST_DISPLAY_LIST, CB_SETCURSEL, *row, 0);
    }

    void update_controls() const noexcept {
        const auto selected_mode = mode();
        EnableWindow(GetDlgItem(dialog_, IDC_HOST_DISPLAY_LIST), selected_mode == HostDisplayMode::FixedPhysical);
        EnableWindow(GetDlgItem(dialog_, IDC_HOST_DISPLAY_REFRESH), selected_mode == HostDisplayMode::FixedPhysical);
        EnableWindow(GetDlgItem(dialog_, IDC_HOST_VDD_DEVICE), selected_mode == HostDisplayMode::ManageVirtual);
    }

    void confirm() {
        const auto selected_mode = mode();
        const auto path = selected_mode == HostDisplayMode::FixedPhysical ? selected_path() : std::wstring{};
        std::wstring vdd_device;
        if (selected_mode == HostDisplayMode::ManageVirtual) {
            const HWND edit = GetDlgItem(dialog_, IDC_HOST_VDD_DEVICE);
            vdd_device.resize(static_cast<std::size_t>(GetWindowTextLengthW(edit)) + 1);
            const auto size = GetWindowTextW(edit, vdd_device.data(), static_cast<int>(vdd_device.size()));
            vdd_device.resize(static_cast<std::size_t>(size));
        }
        const auto current_displays = path.empty() ? std::vector<PhysicalDisplay>{} : enumerate_physical_displays();
        if (selected_mode == HostDisplayMode::ManageVirtual && !virtual_display_instance(vdd_device)) {
            show_error(L"请输入已安装的 ROOT 或 SWD 虚拟显示适配器的完整设备实例路径。");
            SetFocus(GetDlgItem(dialog_, IDC_HOST_VDD_DEVICE));
            return;
        }
        try {
            selection_ = choose_host_display(selected_mode, current_displays, path, vdd_device,
                IsDlgButtonChecked(dialog_, IDC_HOST_CLIP_HISTORY) == BST_CHECKED);
            selection_->send_system_audio = IsDlgButtonChecked(dialog_, IDC_HOST_SYSTEM_AUDIO) == BST_CHECKED;
            if (IsDlgButtonChecked(dialog_, IDC_HOST_FILES_CONFIRM) == BST_CHECKED) {
                selection_->file_clipboard_mode = HostFileClipboardMode::ConfirmEach;
            } else if (IsDlgButtonChecked(dialog_, IDC_HOST_FILES_INBOX) == BST_CHECKED) {
                selection_->file_clipboard_mode = HostFileClipboardMode::ConfirmIntoInbox;
            } else if (IsDlgButtonChecked(dialog_, IDC_HOST_FILES_AUTO) == BST_CHECKED) {
                selection_->file_clipboard_mode = HostFileClipboardMode::Automatic;
            }
        } catch (const std::runtime_error&) {
            show_error(L"未选择实体屏，或选定屏幕已不可用。请刷新后重选，或切回自动。");
            return;
        }
        EndDialog(dialog_, IDOK);
    }

    INT_PTR handle(UINT message, WPARAM wparam) {
        if (message == WM_INITDIALOG) {
            CheckRadioButton(dialog_, IDC_HOST_DISPLAY_AUTO, IDC_HOST_DISPLAY_VIRTUAL, initial_mode_);
            CheckDlgButton(dialog_, IDC_HOST_CLIP_HISTORY, initial_history_ ? BST_CHECKED : BST_UNCHECKED);
            CheckRadioButton(dialog_, IDC_HOST_FILES_OFF, IDC_HOST_FILES_INBOX, IDC_HOST_FILES_OFF);
            SetDlgItemTextW(dialog_, IDC_HOST_VDD_DEVICE, vdd_device_.c_str());
            update_controls();
            if (initial_display_) refresh_displays(initial_display_);
            return TRUE;
        }
        if (message == WM_CLOSE) {
            EndDialog(dialog_, IDCANCEL);
            return TRUE;
        }
        if (message != WM_COMMAND || HIWORD(wparam) != BN_CLICKED) return FALSE;
        switch (LOWORD(wparam)) {
        case IDC_HOST_DISPLAY_AUTO:
        case IDC_HOST_DISPLAY_VIRTUAL:
            update_controls();
            return TRUE;
        case IDC_HOST_DISPLAY_FIXED:
            update_controls();
            refresh_displays();
            return TRUE;
        case IDC_HOST_DISPLAY_REFRESH:
            refresh_displays();
            return TRUE;
        case IDOK:
            confirm();
            return TRUE;
        case IDCANCEL:
            EndDialog(dialog_, IDCANCEL);
            return TRUE;
        default:
            return FALSE;
        }
    }

    HWND dialog_ = nullptr;
    std::optional<std::uint32_t> initial_display_;
    std::wstring vdd_device_;
    bool initial_history_ = false;
    int initial_mode_ = IDC_HOST_DISPLAY_AUTO;
    std::vector<PhysicalDisplay> displays_;
    std::optional<HostDisplaySelection> selection_;
};

} // namespace

std::optional<HostDisplaySelection> show_host_display_panel(std::optional<std::uint32_t> initial_display,
    bool manage_vdd, const std::wstring& vdd_device, bool clipboard_history) {
    return HostDisplayPanel(initial_display, manage_vdd, vdd_device, clipboard_history).show();
}

} // namespace remoe
