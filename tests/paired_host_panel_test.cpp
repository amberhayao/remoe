#include "../src/paired_host_panel_model.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

namespace model = remoe::host_panel_model;
using remoe::PanelConnection;
using model::PanelIssue;

unsigned checks = 0;
unsigned failures = 0;

void expect(std::string_view what, bool ok) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

void test_sites() {
    constexpr std::string_view valid[] = {
        "wss://signal.example.test", "wss://signal.example.test:8443/", "wss://xn--p1ai.example.test.",
        "wss://192.0.2.20:1", "wss://[2001:db8::8]:65535", "wss://localhost",
        "ws://127.0.0.1", "ws://127.12.34.56:9010/", "ws://[::1]:9010", "ws://[0:0:0:0:0:0:0:1]",
    };
    for (const auto url : valid) expect(url, model::valid_signaling_site(url));

    constexpr std::string_view invalid[] = {
        "", "wss://", "wss:///", "https://signal.example.test", "ws://example.test",
        "ws://localhost", "ws://localhost.", "ws://127.0.0.1.example.test", "ws://192.0.2.20",
        "ws://[::ffff:127.0.0.1]", "ws://[2001:db8::8]", "ws://127.1", "ws://2130706433",
        "wss://0x7f000001", "wss://127.1", "wss://127.0.0.999", "wss://0177.0.0.1",
        "wss://user:password@signal.example.test", "wss://user@signal.example.test",
        "wss://user%40signal.example.test", "wss://signal.example.test?access_token=x",
        "wss://signal.example.test#secret", "wss://signal.example.test/secret",
        "wss://signal.example.test/../", "wss://signal.example.test\\@evil.test",
        "wss://signal.example.test:", "wss://signal.example.test:0", "wss://signal.example.test:65536",
        "wss://signal.example.test:+443", "wss://signal.example.test:4.43",
        "wss://signal..example.test", "wss://-hello.example.test", "wss://hello-.example.test",
        "wss://under_score.example.test", "wss://signal.example.test ", "wss://signal.\texample.test",
        "wss://[127.0.0.1]", "wss://[2001:db8::8]garbage", "wss://2001:db8::8",
        "wss://[fe80::1%12]", "wss://[ff02::1]", "wss://[::]", "wss://0.0.0.0",
        "wss://255.255.255.255", "wss://signal.example.test//",
        std::string_view("wss://valid.test\0.invalid", 25),
    };
    for (const auto url : invalid) expect(url, !model::valid_signaling_site(url));
    const std::string too_long_label = "wss://" + std::string(64, 'a') + ".example.test";
    expect("reject DNS label longer than 63 characters", !model::valid_signaling_site(too_long_label));
}

void test_bind() {
    constexpr std::string_view valid[]{"0.0.0.0", "::", "127.0.0.1", "::1", "192.0.2.12", "2001:db8::2", "fd55::1"};
    for (const auto text : valid) {
        const auto ip = model::parse_ip(text);
        expect(text, ip && model::direct_bind_literal(*ip));
    }
    constexpr std::string_view invalid[]{
        "", "*", "localhost", "255.255.255.255", "0.0.0.1", "192.0.2.256",
        "224.0.0.1", "240.10.1.2", "0x7f000001", "0127.0.0.1", "127.1", "ff02::1",
        "fe80::7", "fe80::7%2", "::ffff:127.0.0.1", "::192.0.2.1", "[::1]", " 127.0.0.1",
    };
    for (const auto text : invalid) {
        const auto ip = model::parse_ip(text);
        expect(text, !ip || !model::direct_bind_literal(*ip));
    }
    const auto standard_v4 = model::parse_ip("127.0.0.1");
    const auto standard_v6 = model::parse_ip("0:0:0:0:0:0:0:1");
    const auto other_loopback = model::parse_ip("127.0.0.2");
    expect("standard IPv4 loopback", standard_v4 && model::standard_loopback(*standard_v4));
    expect("standard IPv6 loopback", standard_v6 && model::standard_loopback(*standard_v6));
    expect("other IPv4 loopback still requires assignment", other_loopback && model::loopback(*other_loopback) &&
                                                         !model::standard_loopback(*other_loopback));
    const auto same_host_suffix = model::parse_ip("192.0.2.255");
    const auto network_address = model::parse_ip("192.0.2.0");
    expect("directed broadcast excluded using actual IPv4 prefix", same_host_suffix &&
                                                                !model::ipv4_host_on_prefix(*same_host_suffix, 24));
    expect("same final octet valid for another prefix", same_host_suffix && model::ipv4_host_on_prefix(*same_host_suffix, 23));
    expect("IPv4 /31 accepts both point-to-point hosts", same_host_suffix && model::ipv4_host_on_prefix(*same_host_suffix, 31));
    expect("IPv4 /32 is one unicast host", network_address && model::ipv4_host_on_prefix(*network_address, 32));
    expect("IPv4 network address excluded", network_address && !model::ipv4_host_on_prefix(*network_address, 24));
}

void test_selection_validation() {
    constexpr std::string_view valid_key = "a0B1c2D3e4F5061728394A5b6C7d8E9f0a1B2c3D4e5F60718293A4b5C6d7E8f9";
    expect("standard 256-bit PSK contract", model::kKeyBytes == 32 && model::kKeyHexChars == 64 &&
                                            model::valid_key(valid_key));
    expect("16 hex characters is not a valid shared key", !model::valid_key(valid_key.substr(0, 16)));
    expect("63 hex characters", !model::valid_key(valid_key.substr(0, 63)));
    expect("65 hex characters", !model::valid_key(std::string(valid_key) + "A"));
    expect("reject mixed invalid char of full length", !model::valid_key(std::string(valid_key.substr(0, 63)) + "g"));
    expect("reject trailing whitespace of full length", !model::valid_key(std::string(valid_key.substr(0, 63)) + " "));
    expect("account preselected in UI", model::kInitialConnection == PanelConnection::Managed);
    const remoe::HostPanelSelection defaults;
    expect("direct defaults match CLI and do not grant optional permissions",
           !defaults.audio && !defaults.files && defaults.bind_address == "0.0.0.0" &&
           defaults.port == 5000 && defaults.key.empty());

    model::LaunchInput input{PanelConnection::Invite, "", "*", "0", "invalid", false, false};
    expect("blank site never falls back to default", model::validate_launch(input, true, true).issue == PanelIssue::SignalingSite);
    input.signaling_url = "wss://signal.example.test";
    expect("invite neither requires direct nor reads its inactive fields",
           model::validate_launch(input, false, false).issue == PanelIssue::None);
    for (const auto site : {"wss://signal.example.test", "wss://signal.example.test/"}) {
        input.signaling_url = site;
        const auto check = model::validate_launch(input, false, false);
        const auto selection = model::confirmed_selection(input, check);
        expect("invite points at /signal exactly once", check.issue == PanelIssue::None &&
            selection.signaling_url == "wss://signal.example.test/signal");
    }
    input.connection = PanelConnection::Managed;
    input.files = true;
    const auto managed = model::validate_launch(input, false, false);
    expect("managed with file permission and no compiled audio still passes", managed.issue == PanelIssue::None);
    const auto managed_selection = model::confirmed_selection(input, managed);
    expect("only selected signal mode and file authorization retained",
           managed_selection.connection == PanelConnection::Managed && managed_selection.signaling_url == input.signaling_url &&
           managed_selection.files && !managed_selection.audio && managed_selection.key.empty() &&
           managed_selection.port == defaults.port && managed_selection.bind_address == defaults.bind_address);
    input.files = false;
    input.audio = true;
    expect("audio can be permitted without file permission", model::validate_launch(input, true, false).issue == PanelIssue::None);
    expect("audio request denied if not compiled", model::validate_launch(input, false, false).issue == PanelIssue::AudioUnavailable);

    input = {PanelConnection::Direct, "not-a-url", "127.0.0.1", "1", valid_key, false, false};
    expect("unavailable direct blocked", model::validate_launch(input, true, false).issue == PanelIssue::Connection);
    const auto low = model::validate_launch(input, true, true);
    expect("direct ignores inactive signaling input; inclusive low bound",
           low.issue == PanelIssue::None && low.port == 1 && low.bind && model::standard_loopback(*low.bind));
    const auto direct_selection = model::confirmed_selection(input, low);
    expect("only direct fields retained; both optional permissions remain off",
           direct_selection.connection == PanelConnection::Direct && direct_selection.signaling_url.empty() &&
           direct_selection.port == 1 && direct_selection.bind_address == "127.0.0.1" &&
           direct_selection.key == valid_key && !direct_selection.audio && !direct_selection.files);
    input.port = "65535";
    const auto high = model::validate_launch(input, true, true);
    expect("inclusive high bound", high.issue == PanelIssue::None && high.port == 65535);
    for (const auto raw : {"", "0", "65536", "-1024", "+1024", "1024 ", "1e4", "1024.0", "00001024"}) {
        input.port = raw;
        expect("bad direct port", model::validate_launch(input, true, true).issue == PanelIssue::Port);
    }
    input.port = "47777";
    input.key = "1234567890abcdef";
    expect("direct refuses shortened key", model::validate_launch(input, false, true).issue == PanelIssue::Key);
    input.key = valid_key;
    input.bind_address = "0.0.0.0";
    expect("direct accepts an explicit wildcard bind", model::validate_launch(input, false, true).issue == PanelIssue::None);
}

void test_display_selection() {
    const remoe::PhysicalTarget a{L"fixture-path:A", L"同型号显示器，1920×1080，屏幕 1"};
    const remoe::PhysicalTarget b{L"fixture-path:B", L"同型号显示器，1920×1080，屏幕 1"};
    expect("automatic display is the default in the model and in the result",
           !model::LaunchInput{}.choose_initial_display && remoe::HostPanelSelection{}.physical_target.empty());

    model::LaunchInput input{PanelConnection::Invite, "wss://signal.example.test", "", "", ""};
    input.choose_initial_display = true;
    expect("initial display refuses to launch without a target",
           model::validate_launch(input, false, false).issue == PanelIssue::PhysicalTarget);

    input.physical_target = a.path;
    auto check = model::validate_launch(input, false, false);
    expect("initial display passes the exact path to the host without changing the invite route",
           check.issue == PanelIssue::None && model::confirmed_selection(input, check).physical_target == a.path &&
           model::confirmed_selection(input, check).signaling_url == "wss://signal.example.test/signal");

    input.connection = PanelConnection::Managed;
    check = model::validate_launch(input, false, false);
    expect("initial display works with managed pairing too",
           check.issue == PanelIssue::None && model::confirmed_selection(input, check).physical_target == a.path);

    constexpr std::string_view valid_key = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    input.connection = PanelConnection::Direct;
    input.bind_address = "127.0.0.1";
    input.port = "47777";
    input.key = valid_key;
    check = model::validate_launch(input, false, true);
    expect("initial display works with direct mode without changing the validated bind",
           check.issue == PanelIssue::None && check.port == 47777 &&
           model::confirmed_selection(input, check).physical_target == a.path);

    input.choose_initial_display = false;
    check = model::validate_launch(input, false, true);
    expect("switching back to automatic never forwards an inactive path",
           check.issue == PanelIssue::None && model::confirmed_selection(input, check).physical_target.empty());

    const std::array first{a, b};
    const std::array reordered{b, a};
    const std::array only_other{b};
    const std::array duplicate{a, a, b};
    expect("unselected refresh does not pick the first target", !model::find_physical_target(first, L""));
    expect("exact path finds row zero", model::find_physical_target(first, a.path) == 0u);
    expect("reordered refresh keeps the exact target at its new row",
           model::find_physical_target(reordered, a.path) == 1u);
    expect("unplugged target is not replaced even by a monitor with the same label",
           !model::find_physical_target(only_other, a.path));
    expect("empty enumeration cannot preserve a target", !model::find_physical_target({}, a.path));
    expect("ambiguous repeated path is rejected", !model::find_physical_target(duplicate, a.path));
    expect("ambiguity for one path does not choose or hide another path",
           model::find_physical_target(duplicate, b.path) == 2u);

    const auto initial_summary = model::display_summary(true, a.label);
    expect("initial display remains switchable", initial_summary.find(L"可换屏") != std::wstring::npos);
    expect("initial screen confirmation shows the friendly label, not the physical path",
           initial_summary.find(a.label) != std::wstring::npos && initial_summary.find(a.path) == std::wstring::npos);
    expect("automatic confirmation ignores an inactive monitor label",
           model::display_summary(false, a.label) == model::display_summary(false, L"") &&
           model::display_summary(false, a.label).find(a.label) == std::wstring::npos);
}

} // namespace

int main() {
    test_sites();
    test_bind();
    test_selection_validation();
    test_display_selection();
    std::cout << (checks - failures) << '/' << checks << " panel model checks passed\n";
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
