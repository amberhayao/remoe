#include "video_preferences_controls.h"
#include <array>
#include <stdexcept>
#include <string>
namespace remoe {
namespace {
std::uint32_t control_number(HWND control, std::uint32_t min, std::uint32_t max, const char* label) {
    std::array<wchar_t,32> text{};
    const int length=GetWindowTextLengthW(control);
    if (length<1 || length>=static_cast<int>(text.size()) || GetWindowTextW(control,text.data(),static_cast<int>(text.size()))!=length) {
        throw std::runtime_error(std::string(label)+" is out of range");
    }
    std::uint64_t value=0;
    for(int i=0;i<length;++i) {
        if(text[i]<L'0' || text[i]>L'9' || value>max) throw std::runtime_error(std::string(label)+" is out of range");
        value=value*10+static_cast<unsigned>(text[i]-L'0');
    }
    if(value<min || value>max) throw std::runtime_error(std::string(label)+" is out of range");
    return static_cast<std::uint32_t>(value);
}
}
void apply_video_preferences(const VideoPreferenceControls& controls, const VideoPreferences& value) {
    const VideoPreferences settings=valid_video_preferences(value)?value:VideoPreferences{};
    SetWindowTextW(controls.fps,std::to_wstring(settings.fps).c_str());
    SetWindowTextW(controls.bitrate,std::to_wstring(settings.bitrate_mbps).c_str());
    SetWindowTextW(controls.scale,std::to_wstring(settings.scale_percent).c_str());
    SetWindowTextW(controls.quality,std::to_wstring(settings.quality).c_str());
    SetWindowTextW(controls.audio_bitrate,std::to_wstring(settings.audio_bitrate_kbps).c_str());
    SendMessageW(controls.fixed_quality,BM_SETCHECK,settings.fixed_quality?BST_CHECKED:BST_UNCHECKED,0);
    EnableWindow(controls.quality,settings.fixed_quality);
}
VideoPreferences read_video_preferences(const VideoPreferenceControls& controls,
                                        std::uint32_t inactive_audio_bitrate) {
    auto audio_bitrate = inactive_audio_bitrate;
    try { audio_bitrate = control_number(controls.audio_bitrate,6,510,"Opus kbps"); }
    catch (const std::runtime_error&) { if (!audio_bitrate) throw; }
    return {control_number(controls.fps,1,240,"FPS"),control_number(controls.bitrate,1,1000,"bitrate"),
        control_number(controls.scale,10,100,"scale"),SendMessageW(controls.fixed_quality,BM_GETCHECK,0,0)==BST_CHECKED,
        control_number(controls.quality,1,51,"quality"),audio_bitrate};
}
} // namespace remoe
