#pragma once
#include <cstdint>
#include <filesystem>

namespace remoe {
struct VideoPreferences {
    std::uint32_t fps = 60;
    std::uint32_t bitrate_mbps = 20;
    std::uint32_t scale_percent = 100;
    bool fixed_quality = false;
    std::uint32_t quality = 28;
    std::uint32_t audio_bitrate_kbps = 96;
    bool operator==(const VideoPreferences&) const = default;
};
bool valid_video_preferences(const VideoPreferences& settings) noexcept;
// Paired launcher storage only; never reads the original launcher settings.
// Missing/corrupt/unreadable data
// returns defaults. Optional settings errors must not prevent connecting.
std::filesystem::path video_preferences_path();
VideoPreferences load_video_preferences() noexcept;
bool save_video_preferences(const VideoPreferences& settings) noexcept;
// Explicit paths allow real filesystem tests without touching user settings.
VideoPreferences load_video_preferences(const std::filesystem::path& path) noexcept;
bool save_video_preferences(const std::filesystem::path& path, const VideoPreferences& settings) noexcept;
} // namespace remoe
