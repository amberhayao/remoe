#pragma once

#include "paired_wire.h"

namespace remoe::paired_client_wire {

using paired_wire::Negotiated;
using paired_wire::Result;

struct Answer {
    bool paired = false;
    bool files = false;
    bool adaptation = false;
};

namespace detail {

inline bool space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

inline void skip_space(std::string_view& text) noexcept {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
}

inline bool consume(std::string_view& text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        auto c = text[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != prefix[i]) return false;
    }
    text.remove_prefix(prefix.size());
    return true;
}

// Count noncanonical spellings too: one exact line plus a malformed duplicate
// is ambiguous, including when a duplicate appears in a media section.
inline bool mentions(std::string_view line, std::string_view name) noexcept {
    skip_space(line);
    if (!consume(line, "a")) return false;
    skip_space(line);
    if (!consume(line, "=")) return false;
    skip_space(line);
    if (!consume(line, name.substr(2))) return false;
    return line.empty() || line.front() == ':' || line.front() == '=' || space(line.front());
}

struct Attribute {
    std::string_view name;
    std::string_view suffix;
    bool seen = false;
    bool unique_valid = false;

    void observe(std::string_view line, bool session_level) noexcept {
        if (!mentions(line, name)) return;
        unique_valid = !seen && session_level && line.starts_with(name) &&
                       line.substr(name.size()) == suffix;
        seen = true;
    }
};

} // namespace detail

[[nodiscard]] inline Answer answer_capabilities(std::string_view type,
                                                 std::string_view sdp) noexcept {
    if (type != "answer") return {};
    detail::Attribute paired{paired_wire::kPairedAttribute, ":12"};
    detail::Attribute file{paired_wire::kFileAttribute, ":FCLP"};
    detail::Attribute adapt{paired_wire::kAdaptAttribute, ":1"};
    bool in_media = false;
    while (!sdp.empty()) {
        const auto end = sdp.find('\n');
        auto line = sdp.substr(0, end);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.starts_with("m=")) in_media = true;
        paired.observe(line, !in_media);
        file.observe(line, !in_media);
        adapt.observe(line, !in_media);
        if (end == std::string_view::npos) break;
        sdp.remove_prefix(end + 1);
    }
    if (!in_media || !paired.unique_valid) return {};
    return {true, file.unique_valid, adapt.unique_valid};
}

// One instance per connection. Only feed the accepted raw remote Answer SDP
// and the first outgoing Config; never feed local SDP, WRMS, or video here.
class ClientControl final {
public:
    [[nodiscard]] bool lock_answer(std::string_view type, std::string_view sdp,
                                  bool request_files, bool request_weak_network) noexcept {
        if (type != "answer") return false;
        const auto offers = answer_capabilities(type, sdp);
        std::uint32_t selected = kAnswerLocked;
        if (offers.paired) selected |= kPairedAnswer;
        if (request_files && offers.files) selected |= paired_wire::kClientFile;
        if (request_weak_network && offers.adaptation) selected |= paired_wire::kClientWeakNetwork;
        std::uint32_t empty = 0;
        return answer_.compare_exchange_strong(empty, selected);
    }

    // Call before sending the struct. Commit the exact Config version and flags
    // once, before the host can answer on the control receive thread.
    [[nodiscard]] bool send_config(protocol::ClientConfig& config) noexcept {
        const auto answer = answer_.load();
        if (answer == 0 || config.magic != protocol::kClientConfigMagic ||
            config.version != paired_wire::kLegacyVersion || config.header_size != sizeof(config) ||
            (config.flags & ~paired_wire::kLegacyClientFlags) != 0) return false;
        auto extensions = answer & ~(kAnswerLocked | kPairedAnswer);
        if (config.rate_control != protocol::VideoRateControl::Cbr) {
            extensions &= ~paired_wire::kClientWeakNetwork;
        }
        const auto version = extensions == 0 ? paired_wire::kLegacyVersion : paired_wire::kPairedVersion;
        auto flags = config.flags | extensions;
        // Unmarked v11 hosts may interpret bits 4/5 as text input and file
        // clipboard permissions. Only use the common flags with those hosts.
        if (!(answer & kPairedAnswer))
            flags &= ~(protocol::kClientDisplayModes | protocol::kClientCodecSelection);
        // The host runs its weak-network controller on paced RTP, not the low-latency channel.
        if (extensions & paired_wire::kClientWeakNetwork) flags &= ~protocol::kClientLowLatencyVideo;
        std::uint64_t empty = 0;
        if (!negotiated_.compare_exchange_strong(empty, (std::uint64_t{version} << 32) | flags)) {
            return false;
        }
        config.version = version;
        config.flags = flags;
        return true;
    }

    [[nodiscard]] Negotiated negotiated() const noexcept {
        const auto value = negotiated_.load();
        return {static_cast<std::uint16_t>(value >> 32), static_cast<std::uint32_t>(value)};
    }

    [[nodiscard]] Result send(std::span<std::uint8_t> bytes) const noexcept {
        return translate(bytes, true);
    }

    [[nodiscard]] Result receive(std::span<std::uint8_t> bytes) const noexcept {
        return translate(bytes, false);
    }

private:
    [[nodiscard]] Result translate(std::span<std::uint8_t> bytes, bool outbound) const noexcept {
        const auto kind = paired_wire::classify(bytes);
        if (kind == paired_wire::Kind::Opaque) return Result::Pass;
        if (kind == paired_wire::Kind::Config) return Result::RejectConfig;
        if (kind == paired_wire::Kind::Text) return Result::Reject; // Windows does not opt into TEXT.
        const auto [version, flags] = negotiated();
        if (version == 0 || bytes.size() < 6) return Result::Reject;
        const auto packet_version = paired_wire::read_u16(bytes, 4);
        if (kind == paired_wire::Kind::File) {
            return version == paired_wire::kPairedVersion && (flags & paired_wire::kClientFile) &&
                   paired_wire::valid_file_header(bytes)
                ? Result::Pass : Result::Reject;
        }
        const auto from = outbound ? paired_wire::kLegacyVersion : version;
        const auto to = outbound ? version : paired_wire::kLegacyVersion;
        if (packet_version != from) return Result::Reject;
        if (from == to) return Result::Pass;
        paired_wire::write_version(bytes, to);
        return Result::Rewrite;
    }

    static constexpr std::uint32_t kAnswerLocked = 1u;
    static constexpr std::uint32_t kPairedAnswer = 2u;
    std::atomic<std::uint32_t> answer_{0};
    std::atomic<std::uint64_t> negotiated_{0};
};

} // namespace remoe::paired_client_wire
