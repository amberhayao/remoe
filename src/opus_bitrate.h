#pragma once
#include <charconv>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace remoe {
inline constexpr std::uint32_t kDefaultOpusBitrate = 96000;
inline constexpr std::uint32_t kMinOpusBitrate = 6000;
inline constexpr std::uint32_t kMaxOpusBitrate = 510000;
inline constexpr int kAudioSampleRate = 48000;
inline constexpr int kAudioChannels = 2;
inline constexpr int kAudioFrameSamples = 960; // 20 ms per channel
inline constexpr int kAudioMaxPacketBytes = 1275;

inline bool valid_opus_bitrate(std::uint32_t bitrate) noexcept {
    return bitrate >= kMinOpusBitrate && bitrate <= kMaxOpusBitrate;
}
inline std::string_view trim_opus_parameter(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}
inline bool opus_parameter_name(std::string_view text, std::string_view expected) noexcept {
    if (text.size() != expected.size()) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char lower = text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] + ('a' - 'A')) : text[i];
        if (lower != expected[i]) return false;
    }
    return true;
}

// RFC 7587; match upstream default when absent, reject malformed or duplicate caps.
inline std::optional<std::uint32_t> opus_bitrate_from_fmtp(std::span<const std::string> parameters) noexcept {
    std::optional<std::uint32_t> result;
    for (std::string_view line : parameters) {
        while (!line.empty()) {
            const auto end = line.find(';');
            const auto part = trim_opus_parameter(line.substr(0, end));
            const auto eq = part.find('=');
            if (opus_parameter_name(trim_opus_parameter(part.substr(0, eq)), "maxaveragebitrate")) {
                if (eq == std::string_view::npos || result) return std::nullopt;
                const auto text = trim_opus_parameter(part.substr(eq + 1));
                std::uint32_t value = 0;
                const auto [ptr, error] = std::from_chars(text.data(), text.data() + text.size(), value);
                if (error != std::errc{} || ptr != text.data() + text.size() || !valid_opus_bitrate(value))
                    return std::nullopt;
                result = value;
            }
            if (end == std::string_view::npos) break;
            line.remove_prefix(end + 1);
        }
    }
    return result.value_or(kDefaultOpusBitrate);
}

inline std::optional<std::uint32_t> system_audio_send_bitrate(bool authorized,
    bool peer_recvonly, int payload, std::string_view codec, int clock, std::string_view channels,
    std::span<const std::string> parameters) noexcept {
    if (!authorized || !peer_recvonly || payload < 0 || payload > 127 ||
        !opus_parameter_name(codec, "opus") || clock != kAudioSampleRate || channels != "2")
        return std::nullopt;
    return opus_bitrate_from_fmtp(parameters);
}

inline std::string opus_fmtp(std::uint32_t bitrate) {
    return "minptime=10;stereo=1;sprop-stereo=1;maxaveragebitrate=" + std::to_string(bitrate);
}
} // namespace remoe
