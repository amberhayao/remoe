#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace remoe {

enum class PanelConnection { Managed, Invite, Direct };

struct HostPanelSelection {
    PanelConnection connection = PanelConnection::Managed;
    std::string signaling_url;
    bool audio = false;
    bool files = false;
    std::string bind_address = "0.0.0.0";
    std::uint16_t port = 5000;
    std::string key;
    // This run only. Empty keeps the existing output and session display policy.
    std::wstring physical_target{};
};

// Interactive Windows startup only. Cancellation (including window close) returns no selection.
std::optional<HostPanelSelection> show_host_panel(bool audio_supported, bool direct_supported);

} // namespace remoe
