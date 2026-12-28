#pragma once

#include "session_displays.h"

#include <utility>

namespace remoe {

// Only a successful automatic switch owns a return target. A client selection
// can take ownership of the virtual display without keeping the return target.
class VirtualDisplayFallback {
public:
    [[nodiscard]] static bool should_open(bool managed, bool physical_selected,
                                          bool attached, bool any_physical) noexcept {
        return managed && physical_selected && !attached && !any_physical;
    }

    [[nodiscard]] static std::optional<display_session::Mode> match_mode(
        display_session::Mode size, std::span<const display_session::Mode> modes) {
        if (display_session::valid_mode(size) && std::find(modes.begin(), modes.end(), size) != modes.end())
            return size;
        return std::nullopt;
    }

    void opened(bool switched, std::wstring replaced) {
        if (switched) return_path_ = std::move(replaced);
    }
    void selected(bool switched) {
        if (switched) return_path_.clear();
    }
    [[nodiscard]] bool active() const noexcept { return !return_path_.empty(); }
    [[nodiscard]] bool returns_to(const std::wstring& target, const auto& same_monitor) const {
        return active() && same_monitor(target, return_path_);
    }

private:
    std::wstring return_path_;
};

} // namespace remoe
