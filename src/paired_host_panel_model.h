#pragma once

#include "paired_host_panel.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include "physical_target.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace remoe::host_panel_model {

inline constexpr std::size_t kKeyBytes = 32;
inline constexpr std::size_t kKeyHexChars = 2 * kKeyBytes;
inline constexpr std::size_t kSiteMaxChars = 280;
inline constexpr std::size_t kIpMaxChars = INET6_ADDRSTRLEN - 1;
inline constexpr auto kInitialConnection = PanelConnection::Managed;

constexpr bool digit(char ch) noexcept { return ch >= '0' && ch <= '9'; }
constexpr bool alpha(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

inline bool valid_key(std::string_view key) noexcept {
    return key.size() == kKeyHexChars && std::all_of(key.begin(), key.end(), [](char ch) {
        return digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}

inline std::optional<std::uint16_t> parse_port(std::string_view text, unsigned minimum) noexcept {
    if (text.empty() || text.size() > 5) return std::nullopt;
    unsigned result = 0;
    for (const char ch : text) {
        if (!digit(ch)) return std::nullopt;
        result = result * 10u + static_cast<unsigned>(ch - '0');
    }
    if (result < minimum || result > 65535) return std::nullopt;
    return static_cast<std::uint16_t>(result);
}

struct IpLiteral {
    int family = AF_UNSPEC;
    std::array<unsigned char, 16> bytes{};

    bool operator==(const IpLiteral&) const = default;
};

// Pure lexical conversion; no Winsock startup, socket, DNS or adapter access.
inline std::optional<IpLiteral> parse_ip(std::string_view text) noexcept {
    if (text.empty() || text.size() > kIpMaxChars ||
        text.find_first_not_of("0123456789abcdefABCDEF:.") != std::string_view::npos) {
        return std::nullopt;
    }
    char input[kIpMaxChars + 1]{};
    std::copy(text.begin(), text.end(), input);
    IpLiteral ip;
    if (text.find(':') != std::string_view::npos) {
        IN6_ADDR value{};
        if (InetPtonA(AF_INET6, input, &value) != 1) return std::nullopt;
        ip.family = AF_INET6;
        std::copy_n(value.u.Byte, ip.bytes.size(), ip.bytes.begin());
    } else {
        // Reject non-canonical IPv4 spelling rather than let a later parser interpret it.
        auto remaining = text;
        for (std::size_t i = 0; i != 4; ++i) {
            const auto dot = remaining.find('.');
            const auto octet = remaining.substr(0, dot);
            if ((dot != std::string_view::npos) != (i < 3) || octet.empty() || octet.size() > 3 ||
                (octet.size() > 1 && octet.front() == '0')) return std::nullopt;
            unsigned n = 0;
            for (const char ch : octet) {
                if (!digit(ch)) return std::nullopt;
                n = n * 10u + static_cast<unsigned>(ch - '0');
            }
            if (n > 255) return std::nullopt;
            ip.bytes[i] = static_cast<unsigned char>(n);
            if (dot != std::string_view::npos) remaining.remove_prefix(dot + 1);
        }
        ip.family = AF_INET;
    }
    return ip;
}

inline bool ipv6_loopback(const IpLiteral& ip) noexcept {
    return ip.family == AF_INET6 && ip.bytes.back() == 1 &&
        std::all_of(ip.bytes.begin(), ip.bytes.end() - 1, [](auto b) { return b == 0; });
}

inline bool loopback(const IpLiteral& ip) noexcept {
    return (ip.family == AF_INET && ip.bytes[0] == 127) || ipv6_loopback(ip);
}

inline bool standard_loopback(const IpLiteral& ip) noexcept {
    return (ip.family == AF_INET && ip.bytes[0] == 127 && ip.bytes[1] == 0 &&
            ip.bytes[2] == 0 && ip.bytes[3] == 1) || ipv6_loopback(ip);
}

inline bool unicast(const IpLiteral& ip) noexcept {
    if (ip.family == AF_INET) return ip.bytes[0] != 0 && ip.bytes[0] < 224;
    if (ip.family != AF_INET6 || ip.bytes[0] == 0xff) return false;
    if (ipv6_loopback(ip)) return true;
    // Reject unspecified and IPv4-compatible/mapped forms. Use an explicit IPv4 instead.
    const bool zero_prefix = std::all_of(ip.bytes.begin(), ip.bytes.begin() + 10,
                                        [](auto b) { return b == 0; });
    return !zero_prefix || !((ip.bytes[10] == 0 && ip.bytes[11] == 0) ||
                             (ip.bytes[10] == 0xff && ip.bytes[11] == 0xff));
}

inline bool any_interface(const IpLiteral& ip) noexcept {
    return (ip.family == AF_INET || ip.family == AF_INET6) &&
           std::all_of(ip.bytes.begin(), ip.bytes.end(), [](auto b) { return b == 0; });
}

inline bool direct_bind_literal(const IpLiteral& ip) noexcept {
    if (any_interface(ip)) return true;
    // The existing listener takes an unscoped IP. A link-local IPv6 address is ambiguous.
    const bool link_local = ip.family == AF_INET6 && ip.bytes[0] == 0xfe && (ip.bytes[1] & 0xc0) == 0x80;
    return unicast(ip) && !link_local;
}

inline bool ipv4_host_on_prefix(const IpLiteral& ip, unsigned prefix) noexcept {
    if (ip.family != AF_INET || prefix >= 31) return true; // /31 and /32 have no broadcast.
    unsigned value = 0;
    for (std::size_t i = 0; i != 4; ++i) value = (value << 8) | ip.bytes[i];
    const unsigned host_mask = 0xffffffffu >> prefix;
    const unsigned host = value & host_mask;
    return host != 0 && host != host_mask;
}

inline bool valid_dns_name(std::string_view text) noexcept {
    if (!text.empty() && text.back() == '.') text.remove_suffix(1);
    if (text.empty() || text.size() > 253 || text.back() == '.') return false;
    for (;;) {
        const auto dot = text.find('.');
        const auto label = text.substr(0, dot);
        const auto alnum = [](char ch) { return alpha(ch) || digit(ch); };
        if (label.empty() || label.size() > 63 || !alnum(label.front()) || !alnum(label.back()) ||
            !std::all_of(label.begin(), label.end(), [&](char ch) { return alnum(ch) || ch == '-'; })) {
            return false;
        }
        // Reject alternate numeric host spelling (short/octal/hexadecimal IPv4).
        if (dot == std::string_view::npos) {
            const auto hex = [](char ch) {
                return digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
            };
            return std::any_of(label.begin(), label.end(), alpha) &&
                !(label.size() > 2 && label[0] == '0' && (label[1] == 'x' || label[1] == 'X') &&
                  std::all_of(label.begin() + 2, label.end(), hex));
        }
        text.remove_prefix(dot + 1);
    }
}

// Accept a site origin, optionally followed by /, never a path that could carry
// credentials (or be silently ignored by the managed host endpoint). ws is numeric loopback only.
inline bool valid_signaling_site(std::string_view url) noexcept {
    if (url.size() > kSiteMaxChars) return false;
    const bool encrypted = url.starts_with("wss://");
    if (!encrypted && !url.starts_with("ws://")) return false;
    url.remove_prefix(encrypted ? 6 : 5);
    if (!url.empty() && url.back() == '/') url.remove_suffix(1);
    if (url.empty() || url.find_first_of("/?#@%\\") != std::string_view::npos) return false;

    std::string_view host;
    std::string_view suffix;
    const bool bracketed = url.front() == '[';
    if (bracketed) {
        const auto bracket = url.find(']');
        if (bracket == std::string_view::npos) return false;
        host = url.substr(1, bracket - 1);
        suffix = url.substr(bracket + 1);
    } else {
        const auto colon = url.find(':');
        host = url.substr(0, colon);
        if (colon != std::string_view::npos) suffix = url.substr(colon);
    }
    if (!suffix.empty() && (suffix.front() != ':' || !parse_port(suffix.substr(1), 1))) return false;
    if (const auto ip = parse_ip(host)) {
        if (bracketed != (ip->family == AF_INET6) || !unicast(*ip)) return false;
        return encrypted || loopback(*ip);
    }
    return encrypted && !bracketed && valid_dns_name(host);
}

// A refreshed/reordered list must preserve only the exact, unique device path.
// Labels and row numbers are display data, never target identities.
inline std::optional<std::size_t> find_physical_target(std::span<const PhysicalTarget> targets,
                                                       std::wstring_view path) noexcept {
    if (path.empty()) return std::nullopt;
    std::optional<std::size_t> match;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (targets[i].path != path) continue;
        if (match) return std::nullopt;
        match = i;
    }
    return match;
}

inline std::wstring display_summary(bool choose_initial_display, std::wstring_view label) {
    if (!choose_initial_display) return L"初始屏幕：自动（可换屏）";
    std::wstring summary = L"初始屏幕（可换屏）：";
    summary += label;
    return summary;
}

enum class PanelIssue { None, Connection, AudioUnavailable, SignalingSite, BindLiteral, Port, Key, PhysicalTarget };

struct LaunchInput {
    PanelConnection connection = kInitialConnection;
    std::string_view signaling_url;
    std::string_view bind_address;
    std::string_view port;
    std::string_view key;
    bool audio = false;
    bool files = false;
    bool choose_initial_display = false;
    std::wstring_view physical_target{};
};

struct Validation {
    PanelIssue issue = PanelIssue::None;
    std::optional<IpLiteral> bind;
    std::uint16_t port = 0;
};

inline Validation validate_launch(const LaunchInput& input, bool audio_supported, bool direct_supported) noexcept {
    if (input.audio && !audio_supported) return {PanelIssue::AudioUnavailable, std::nullopt, 0};
    if (input.choose_initial_display && input.physical_target.empty()) return {PanelIssue::PhysicalTarget, std::nullopt, 0};
    switch (input.connection) {
        case PanelConnection::Managed:
        case PanelConnection::Invite:
            if (!valid_signaling_site(input.signaling_url)) return {PanelIssue::SignalingSite, std::nullopt, 0};
            return {};
        case PanelConnection::Direct: {
            if (!direct_supported) return {PanelIssue::Connection, std::nullopt, 0};
            const auto ip = parse_ip(input.bind_address);
            if (!ip || !direct_bind_literal(*ip)) return {PanelIssue::BindLiteral, std::nullopt, 0};
            const auto port = parse_port(input.port, 1);
            if (!port) return {PanelIssue::Port, std::nullopt, 0};
            if (!valid_key(input.key)) return {PanelIssue::Key, std::nullopt, 0};
            return {PanelIssue::None, ip, *port};
        }
    }
    return {PanelIssue::Connection, std::nullopt, 0};
}

// Call only after validation and the final explicit confirmation. Do not leak
// inactive-mode fields (in particular a previous direct key) to the caller.
inline HostPanelSelection confirmed_selection(const LaunchInput& input, const Validation& checked) {
    HostPanelSelection selection;
    selection.connection = input.connection;
    selection.audio = input.audio;
    selection.files = input.files;
    if (input.choose_initial_display) selection.physical_target = input.physical_target;
    if (input.connection == PanelConnection::Direct) {
        selection.bind_address = input.bind_address;
        selection.port = checked.port;
        selection.key = input.key;
    } else {
        selection.signaling_url = input.signaling_url;
        // Anonymous invitations use the exact WebSocket URL, unlike managed pairing
        // which derives its own /host and /api endpoints from a bare site origin.
        if (input.connection == PanelConnection::Invite) {
            if (selection.signaling_url.ends_with('/')) selection.signaling_url.pop_back();
            selection.signaling_url += "/signal";
        }
    }
    return selection;
}

} // namespace remoe::host_panel_model
