#pragma once

#include "physical_display.h"
#include "session_displays.h"

#include <cstdio>
#include <utility>

namespace remoe {

// Scope is one connection (or the explicitly enabled headless startup fallback).
// Nothing is installed, persisted, or elevated here.
class ManagedVirtualDisplay {
public:
    explicit ManagedVirtualDisplay(std::wstring instance) : instance_(std::move(instance)) {}
    ManagedVirtualDisplay(const ManagedVirtualDisplay&) = delete;
    ManagedVirtualDisplay& operator=(const ManagedVirtualDisplay&) = delete;
    ~ManagedVirtualDisplay() { restore(); }

    [[nodiscard]] bool available() const {
        return !instance_.empty() && virtual_display_manageable(instance_);
    }
    [[nodiscard]] bool enable() {
        bool changed = false;
        const bool ok = available() && enable_virtual_display(instance_, changed);
        enabled_here_ |= changed;
        return ok;
    }
    [[nodiscard]] std::optional<PhysicalDisplay> active() const { return find_virtual_display(instance_); }
    [[nodiscard]] const std::wstring& instance() const { return instance_; }

    [[nodiscard]] static std::vector<display_session::Mode> modes(const PhysicalDisplay& target,
                                                                  bool catalog_limit = true) {
        std::vector<display_session::Mode> result;
        for (DWORD i = 0; ; ++i) {
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (!EnumDisplaySettingsW(target.source_name.c_str(), i, &mode)) break;
            const display_session::Mode size{mode.dmPelsWidth, mode.dmPelsHeight};
            if (display_session::valid_mode(size) && std::find(result.begin(), result.end(), size) == result.end())
                result.push_back(size);
        }
        std::sort(result.begin(), result.end(), [](auto a, auto b) {
            return a.width != b.width ? a.width < b.width : a.height < b.height;
        });
        if (catalog_limit && result.size() > display_session::max_rows) result.resize(display_session::max_rows);
        return result;
    }

    [[nodiscard]] bool resize(display_session::Mode size, bool catalog_limit = true) {
        const auto target = active();
        if (!target || !available()) return false;
        const auto choices = modes(*target, catalog_limit);
        if (std::find(choices.begin(), choices.end(), size) == choices.end()) return false;
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        if (!EnumDisplaySettingsW(target->source_name.c_str(), ENUM_CURRENT_SETTINGS, &current)) return false;
        if (size == display_session::Mode{current.dmPelsWidth, current.dmPelsHeight}) return true;
        if (original_ && !display_detail::same_display_name(path_.c_str(), target->monitor_path.c_str())) return false;
        std::wstring restore_path = original_ ? std::wstring{} : target->monitor_path;
        DEVMODEW requested = current;
        requested.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        requested.dmPelsWidth = size.width;
        requested.dmPelsHeight = size.height;
        if (ChangeDisplaySettingsExW(target->source_name.c_str(), &requested, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL ||
            ChangeDisplaySettingsExW(target->source_name.c_str(), &requested, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL) return false;
        if (!original_) {
            original_ = current;
            path_ = std::move(restore_path);
        }
        return true;
    }

    // Both scopes manage the same adapter. Keep the oldest snapshot when a
    // manual selection adopts the automatic fallback for the rest of the session.
    void adopt(ManagedVirtualDisplay& fallback) noexcept {
        enabled_here_ |= std::exchange(fallback.enabled_here_, false);
        if (!original_) {
            original_ = fallback.original_;
            path_.swap(fallback.path_);
        }
        fallback.original_.reset();
    }

    void restore() noexcept {
        try {
            if (original_) {
                const auto target = active();
                original_->dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
                if (!target || !display_detail::same_display_name(path_.c_str(), target->monitor_path.c_str()) ||
                    ChangeDisplaySettingsExW(target->source_name.c_str(), &*original_, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL)
                    std::fprintf(stderr, "Could not restore the managed virtual display mode.\n");
                original_.reset();
            }
            if (enabled_here_ && !disable_virtual_display(instance_))
                std::fprintf(stderr, "Could not restore the managed virtual adapter state.\n");
            enabled_here_ = false;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "Could not restore managed virtual display: %s\n", error.what());
            if (enabled_here_) (void)disable_virtual_display(instance_);
            enabled_here_ = false;
            original_.reset();
        }
    }

private:
    std::wstring instance_;
    bool enabled_here_ = false;
    std::wstring path_;
    std::optional<DEVMODEW> original_;
};

} // namespace remoe
