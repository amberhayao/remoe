#pragma once
#include "video_preferences.h"
#include <windows.h>
namespace remoe {
struct VideoPreferenceControls {
    HWND fps;
    HWND bitrate;
    HWND scale;
    HWND fixed_quality;
    HWND quality;
    HWND audio_bitrate;
};
void apply_video_preferences(const VideoPreferenceControls& controls, const VideoPreferences& settings);
VideoPreferences read_video_preferences(const VideoPreferenceControls& controls,
                                        std::uint32_t inactive_audio_bitrate = 0);
} // namespace remoe
