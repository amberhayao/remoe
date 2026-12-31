#include "video_preferences.h"
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <array>
#include <atomic>
#include <stdexcept>
#include <string>

namespace remoe {
namespace {
constexpr std::uint32_t kMagic = 0x31565052; // RPV1
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kLegacyMagic = 0x31515652; // RVQ1
using Record = std::array<unsigned char, 36>;
std::atomic_uint64_t temporary_sequence{0};
struct File {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};
void write_u32(Record& bytes, std::size_t offset, std::uint32_t value) {
    for (int i=0;i<4;++i) bytes[offset+i] = static_cast<unsigned char>(value>>(8*i));
}
std::uint32_t read_u32(const Record& bytes, std::size_t offset) {
    std::uint32_t value=0;
    for(int i=0;i<4;++i) value |= std::uint32_t(bytes[offset+i])<<(8*i);
    return value;
}
std::uint32_t checksum(const Record& bytes, std::size_t length = 32) {
    std::uint32_t hash=2166136261u;
    for(std::size_t i=0;i<length;++i) { hash ^= bytes[i]; hash *= 16777619u; }
    return hash;
}
}
bool valid_video_preferences(const VideoPreferences& value) noexcept {
    return value.fps >= 1 && value.fps <= 240 && value.bitrate_mbps >= 1 && value.bitrate_mbps <= 1000 &&
        value.scale_percent >= 10 && value.scale_percent <= 100 && value.quality >= 1 && value.quality <= 51 &&
        value.audio_bitrate_kbps >= 6 && value.audio_bitrate_kbps <= 510;
}
std::filesystem::path video_preferences_path() {
    PWSTR raw=nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw))) {
        throw std::runtime_error("Could not locate video preferences directory");
    }
    const std::filesystem::path result=std::filesystem::path(raw)/L"remoe-paired"/L"client-video-settings.bin";
    CoTaskMemFree(raw);
    return result;
}
namespace {
VideoPreferences read_preferences(const std::filesystem::path& path, bool legacy) noexcept {
    try {
        File file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (file.handle==INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file.handle,&length) ||
            (length.QuadPart!=sizeof(Record) && !(legacy && length.QuadPart==32))) return {};
        Record bytes{};
        const auto size = static_cast<DWORD>(length.QuadPart);
        DWORD read=0;
        if (!ReadFile(file.handle,bytes.data(),size,&read,nullptr) || read!=size) return {};
        const auto version = legacy ? (size == 32 ? 1u : 2u) : kVersion;
        if (read_u32(bytes,0)!=(legacy ? kLegacyMagic : kMagic) || read_u32(bytes,4)!=version ||
            read_u32(bytes,size-4)!=checksum(bytes,size-4) || read_u32(bytes,20)>1) return {};
        VideoPreferences result{read_u32(bytes,8),read_u32(bytes,12),read_u32(bytes,16),
                                read_u32(bytes,20)!=0,read_u32(bytes,24),
                                size == 32 ? VideoPreferences{}.audio_bitrate_kbps : read_u32(bytes,28)};
        return valid_video_preferences(result) ? result : VideoPreferences{};
    } catch (...) { return {}; }
}
} // namespace
VideoPreferences load_video_preferences(const std::filesystem::path& path) noexcept {
    return read_preferences(path, false);
}
VideoPreferences load_video_preferences(const std::filesystem::path& path,
                                        const std::filesystem::path& legacy_path) noexcept {
    std::error_code error;
    if (!std::filesystem::exists(path, error) && !error) return read_preferences(legacy_path, true);
    return load_video_preferences(path);
}
bool save_video_preferences(const std::filesystem::path& path, const VideoPreferences& value) noexcept {
    if (!valid_video_preferences(value)) return false;
    try {
        Record bytes{};
        write_u32(bytes,0,kMagic); write_u32(bytes,4,kVersion);
        write_u32(bytes,8,value.fps); write_u32(bytes,12,value.bitrate_mbps);
        write_u32(bytes,16,value.scale_percent); write_u32(bytes,20,value.fixed_quality?1u:0u);
        write_u32(bytes,24,value.quality); write_u32(bytes,28,value.audio_bitrate_kbps);
        write_u32(bytes,32,checksum(bytes));
        std::error_code error;
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(),error);
        if (error) return false;
        const auto temporary=path.wstring()+L".tmp-"+std::to_wstring(GetCurrentProcessId())+L"-"+
            std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(++temporary_sequence);
        File file{CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)};
        if (file.handle==INVALID_HANDLE_VALUE) return false;
        DWORD written=0;
        const bool saved=WriteFile(file.handle,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr) &&
            written==bytes.size() && FlushFileBuffers(file.handle);
        CloseHandle(file.handle); file.handle=INVALID_HANDLE_VALUE;
        if (!saved || !MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(temporary.c_str()); return false;
        }
        return true;
    } catch (...) { return false; }
}
VideoPreferences load_video_preferences() noexcept {
    try {
        const auto path = video_preferences_path();
        const auto legacy = path.parent_path().parent_path() / L"remoe" / path.filename();
        return load_video_preferences(path, legacy);
    } catch (...) { return {}; }
}
bool save_video_preferences(const VideoPreferences& settings) noexcept {
    try { return save_video_preferences(video_preferences_path(),settings); } catch (...) { return false; }
}
} // namespace remoe
