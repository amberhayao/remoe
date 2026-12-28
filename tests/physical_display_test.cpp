#include "physical_display.h"
#include "host_display_panel.h"
#include "virtual_display_fallback.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::logic_error(message);
}

template <typename Operation>
void require_rejected(Operation operation, const char* message) {
    try { operation(); } catch (const std::runtime_error&) { return; }
    throw std::logic_error(message);
}

void check_physical_path_filter() {
    using remoe::display_detail::is_active_physical_path;
    DISPLAYCONFIG_PATH_INFO path{};
    path.targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    path.targetInfo.targetAvailable = TRUE;
    require(!is_active_physical_path(path), "inactive paths are not offered");
    path.flags = DISPLAYCONFIG_PATH_ACTIVE;
    require(is_active_physical_path(path), "active HDMI path is offered");
    path.targetInfo.targetAvailable = FALSE;
    require(!is_active_physical_path(path), "forced but unavailable paths are not offered");
    path.targetInfo.targetAvailable = TRUE;
    for (const auto port : {DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL,
                           DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL}) {
        path.targetInfo.outputTechnology = port;
        require(is_active_physical_path(path), "known physical connectors are offered");
    }
    for (const auto port : {DISPLAYCONFIG_OUTPUT_TECHNOLOGY_MIRACAST,
                           DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED,
                           DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL,
                           DISPLAYCONFIG_OUTPUT_TECHNOLOGY_OTHER}) {
        path.targetInfo.outputTechnology = port;
        require(!is_active_physical_path(path), "nonphysical or unknown connectors are excluded");
    }
}

void check_selection() {
    using remoe::PhysicalDisplay;
    using remoe::select_physical_display;
    using remoe::display_detail::find_physical_display;
    using remoe::display_detail::normalize_physical_displays;
    std::vector<PhysicalDisplay> original{
        {L"panel-b", L"display1", L"second"},
        {L"panel-a", L"display2", L"first"},
        {L"panel-d", L"display2", L"clone"},
        {L"PANEL-A", L"display2", L"duplicate"},
        {L"panel-c", L"", L"missing source"},
        {L"", L"display3", L"missing monitor path"},
    };
    auto shuffled = original;
    std::reverse(shuffled.begin(), shuffled.end());
    normalize_physical_displays(original);
    normalize_physical_displays(shuffled);
    require(original.size() == 3 && shuffled.size() == 3, "missing metadata or duplicate target was listed");
    for (std::uint32_t index = 0; index < 3; ++index) {
        require(remoe::display_detail::same_display_name(original[index].monitor_path.c_str(),
                                                        shuffled[index].monitor_path.c_str()),
                "index depends on enumeration order");
    }
    require(select_physical_display(original, 0).source_name == L"display2", "list order is tied to backend numbering");
    require(select_physical_display(original, 2).source_name == L"display2", "cloned physical targets were collapsed");
    require_rejected([&] { (void)select_physical_display(original, 3); }, "out of range index accepted");
    require_rejected([&] { (void)select_physical_display({}, 0); }, "empty enumeration selected a fallback");
    original[0].source_name = L"display7";
    require(find_physical_display(original, L"PANEL-A").source_name == L"display7", "recovery retained stale source numbering");
    original.erase(original.begin());
    require_rejected([&] { (void)find_physical_display(original, L"panel-a"); }, "disconnected physical monitor fell back");
}

void check_capture_source() {
    const auto physical = [](const std::wstring& path) { return L"physical:" + path; };
    const auto managed = [](const std::wstring& path, const std::wstring& instance) {
        if (path == L"detached") throw std::runtime_error("missing virtual display");
        return instance + L":" + path;
    };
    using remoe::display_detail::resolve_capture_source;
    require(resolve_capture_source({}, {}, physical, managed).empty(), "automatic output changed");
    require(resolve_capture_source(L"A", {}, physical, managed) == L"physical:A", "fixed path changed");
    require(resolve_capture_source(L"A", L"V", physical, managed) == L"V:A", "managed target lost on reopen");
    require_rejected([&] { resolve_capture_source(L"detached", L"V", physical, managed); },
                     "lost managed display must never resolve as a physical one");
}

void check_panel_selection() {
    using remoe::HostDisplayMode;
    using remoe::PhysicalDisplay;
    const std::vector<PhysicalDisplay> refreshed{
        {L"other-display", L"DISPLAY3", L"same label"},
        {L"panel-A", L"DISPLAY7", L"same label"},
    };
    const auto fixed = remoe::choose_host_display(HostDisplayMode::FixedPhysical, refreshed,
        L"PANEL-a", L"unused-instance", true);
    require(fixed.physical_display == 1u && fixed.monitor_path == L"panel-A" &&
            fixed.vdd_device.empty() && fixed.clipboard_history,
            "A reordered list changed the pinned monitor or leaked a virtual choice");
    require_rejected([&] { (void)remoe::choose_host_display(HostDisplayMode::FixedPhysical,
        refreshed, L"disconnected-panel", {}, false); }, "A missing pinned display fell back");
    const auto automatic = remoe::choose_host_display(HostDisplayMode::Automatic, {},
        fixed.monitor_path, L"unused-instance", false);
    require(!automatic.physical_display && automatic.monitor_path.empty() &&
            automatic.vdd_device.empty() && !automatic.clipboard_history,
            "Switching back to automatic retained another mode or history");
    const auto virtual_display = remoe::choose_host_display(HostDisplayMode::ManageVirtual,
        refreshed, fixed.monitor_path, L"instance-fixture", false);
    require(!virtual_display.physical_display && virtual_display.monitor_path.empty() &&
            virtual_display.vdd_device == L"instance-fixture" && !virtual_display.clipboard_history,
            "Virtual management retained the fixed physical selection");
    require_rejected([&] { (void)remoe::choose_host_display(HostDisplayMode::ManageVirtual,
        {}, {}, {}, true); }, "Virtual management without a selected instance was accepted");
}

void check_virtual_fallback() {
    using remoe::VirtualDisplayFallback;
    using remoe::display_session::Mode;
    require(VirtualDisplayFallback::should_open(true, true, false, false), "lost physical target needs fallback");
    require(!VirtualDisplayFallback::should_open(false, true, false, false), "unmanaged or fixed target enabled VDD");
    require(!VirtualDisplayFallback::should_open(true, false, false, false), "virtual selection became a physical takeover");
    require(!VirtualDisplayFallback::should_open(true, true, true, false), "attached target triggered takeover");
    require(!VirtualDisplayFallback::should_open(true, true, false, true), "available physical fallback was skipped");

    constexpr Mode wide{3440, 1440};
    constexpr std::array modes{Mode{1920, 1080}, wide, Mode{3840, 2160}};
    require(VirtualDisplayFallback::match_mode(wide, modes) == wide, "lost ultrawide mode was not inherited");
    require(!VirtualDisplayFallback::match_mode({2560, 1440}, modes), "fallback guessed an unsupported mode");
    require(!VirtualDisplayFallback::match_mode({}, modes), "unknown physical mode changed VDD");

    const auto same_monitor = [](const std::wstring& a, const std::wstring& b) {
        return remoe::display_detail::same_display_name(a.c_str(), b.c_str());
    };
    VirtualDisplayFallback fallback;
    fallback.opened(false, L"panel-a");
    require(!fallback.active() && !fallback.returns_to(L"panel-a", same_monitor), "failed takeover armed a return");
    fallback.opened(true, L"panel-a");
    const remoe::PhysicalDisplay original{L"PANEL-A", L"DISPLAY3", L"original"};
    const remoe::PhysicalDisplay other{L"panel-b", L"DISPLAY3", L"other"};
    require(fallback.active() && fallback.returns_to(original.monitor_path, same_monitor) &&
            !fallback.returns_to(other.monitor_path, same_monitor), "return used output name instead of monitor identity");
    fallback.selected(false);
    require(fallback.returns_to(original.monitor_path, same_monitor), "failed switch discarded the original monitor");
    fallback.selected(true);
    require(!fallback.active() && !fallback.returns_to(original.monitor_path, same_monitor),
            "successful return or manual selection kept the automatic target");
}

void check_index_parsing() {
    using remoe::parse_physical_display_index;
    require(parse_physical_display_index("0") == 0, "first display must be selectable");
    require(parse_physical_display_index("4294967295") == (std::numeric_limits<std::uint32_t>::max)(),
            "index must not wrap during parsing");
    for (const auto value : {"", "-1", "+1", " 1", "1 ", "0x10", "1.0", "4294967296"}) {
        require_rejected([&] { (void)parse_physical_display_index(value); }, "invalid physical display index accepted");
    }
}

} // namespace

int main() {
    try {
        check_physical_path_filter();
        check_selection();
        check_panel_selection();
        check_capture_source();
        check_virtual_fallback();
        check_index_parsing();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
