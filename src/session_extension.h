#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace remoe {

// These flags are local only. Neither ClientConfig nor the version of other messages changes.
enum class SessionExtension : std::uint8_t {
    TextEdits = 1, ClipboardHistory = 2, Displays = 4, FileClipboard = 8,
    WeakNetwork = 16, AdaptiveResolution = 32
};

struct ControlExtension {
    SessionExtension flag;
    std::string_view attribute;
};

inline constexpr std::array kControlExtensions{
    ControlExtension{SessionExtension::TextEdits, "x-remoe-text-edits:1"},
    ControlExtension{SessionExtension::ClipboardHistory, "x-remoe-clipboard-history:1"},
    ControlExtension{SessionExtension::Displays, "x-remoe-displays:1"},
    ControlExtension{SessionExtension::FileClipboard, "x-remoe-file-clipboard:1"},
    ControlExtension{SessionExtension::WeakNetwork, "x-remoe-weak-network:1"},
    ControlExtension{SessionExtension::AdaptiveResolution, "x-remoe-adaptive-resolution:1"},
};

// Called only for an offer at the host. A duplicate or conflicting version
// disables that extension, without changing how unrelated messages are handled.
inline unsigned accepted_control_extensions(std::span<const std::string> attributes,
                                            std::span<const SessionExtension> handlers) {
    unsigned result = 0;
    for (const auto& [flag, attribute] : kControlExtensions) {
        if (std::find(handlers.begin(), handlers.end(), flag) == handlers.end()) continue;
        const auto prefix = attribute.substr(0, attribute.find(':') + 1);
        if (std::count_if(attributes.begin(), attributes.end(), [&](const auto& item) {
                return item.starts_with(prefix);
            }) == 1 && std::find(attributes.begin(), attributes.end(), attribute) != attributes.end()) {
            result |= static_cast<unsigned>(flag);
        }
    }
    return result;
}

} // namespace remoe
