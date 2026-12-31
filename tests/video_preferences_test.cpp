#include "video_preferences.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
using remoe::VideoPreferences;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Scratch {
    fs::path path;
    explicit Scratch(const fs::path& root)
        : path(root / (L"remoe-paired-preferences-" + std::to_wstring(GetCurrentProcessId()) +
                       L"-" + std::to_wstring(GetTickCount64()))) {
        require(fs::create_directory(path), "Scratch directory already exists");
    }
    ~Scratch() { std::error_code error; fs::remove_all(path, error); }
};

void write_bytes(const fs::path& path, const std::vector<char>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(static_cast<bool>(out), "Could not write synthetic test record");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        Scratch scratch(argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path());
        const auto file = scratch.path / L"视频参数.bin";
        const auto store = remoe::video_preferences_path();
        require(store.parent_path().filename() == L"remoe-paired", "Paired store is not isolated");
        require(remoe::load_video_preferences(file) == VideoPreferences{}, "Missing file did not use defaults");

        const VideoPreferences cbr{30, 4, 75, false, 31, 32};
        const VideoPreferences quality{144, 88, 60, true, 19, 192};
        require(remoe::save_video_preferences(file, cbr) && remoe::load_video_preferences(file) == cbr,
                "CBR settings did not round-trip");
        require(remoe::save_video_preferences(file, quality) && remoe::load_video_preferences(file) == quality,
                "Fixed quality settings did not round-trip");

        for (auto kbps : {5u, 511u}) {
            auto bad = quality;
            bad.audio_bitrate_kbps = kbps;
            require(!remoe::save_video_preferences(file, bad) && remoe::load_video_preferences(file) == quality,
                    "Invalid Opus bitrate replaced a valid file");
        }
        require(remoe::valid_video_preferences({1, 1, 10, true, 1, 6}), "Lower boundary rejected");
        require(remoe::valid_video_preferences({240, 1000, 100, false, 51, 510}), "Upper boundary rejected");

        std::vector<char> bytes;
        {
            std::ifstream in(file, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        require(bytes.size() == 36, "Unexpected settings record size");
        const auto original = scratch.path / L"original.bin";
        const auto paired = scratch.path / L"paired.bin";
        auto legacy = bytes;
        legacy[0] = 'R'; legacy[1] = 'V'; legacy[2] = 'Q'; legacy[3] = '1';
        auto write_legacy = [&](char version) {
            legacy[4] = version;
            const auto length = legacy.size() - 4;
            std::uint32_t hash = 2166136261u;
            for (std::size_t i = 0; i < length; ++i)
                hash = (hash ^ static_cast<unsigned char>(legacy[i])) * 16777619u;
            for (int i = 0; i < 4; ++i) legacy[length+i] = static_cast<char>(hash >> (8*i));
            write_bytes(original, legacy);
        };
        write_legacy(2);
        require(remoe::load_video_preferences(paired, original) == quality && !fs::exists(paired),
                "Missing paired store did not inherit original settings read-only");
        legacy[8] ^= 1;
        write_bytes(original, legacy);
        require(remoe::load_video_preferences(paired, original) == VideoPreferences{},
                "Corrupt original settings accepted");
        legacy[8] ^= 1;
        legacy.resize(32);
        write_legacy(1);
        auto v1 = quality;
        v1.audio_bitrate_kbps = 96;
        require(remoe::load_video_preferences(paired, original) == v1, "Original v1 settings lost");
        require(remoe::save_video_preferences(paired, cbr) &&
                remoe::load_video_preferences(paired, original) == cbr, "New settings did not take precedence");
        write_bytes(paired, {});
        require(remoe::load_video_preferences(paired, original) == VideoPreferences{},
                "Corrupt paired store unexpectedly reverted to original settings");
        fs::remove(paired);
        require(remoe::load_video_preferences(paired, original) == v1, "Original store was overwritten");

        auto altered = bytes;
        altered[8] ^= 1;
        write_bytes(file, altered);
        require(remoe::load_video_preferences(file) == VideoPreferences{}, "Corrupt record did not use defaults");
        altered.resize(12);
        write_bytes(file, altered);
        require(remoe::load_video_preferences(file) == VideoPreferences{}, "Short record did not use defaults");
        require(remoe::save_video_preferences(file, quality), "Could not recover from corrupt data");

        const HANDLE locked = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                          OPEN_EXISTING, 0, nullptr);
        require(locked != INVALID_HANDLE_VALUE, "Failed to lock the test file");
        const bool refused_replace = !remoe::save_video_preferences(file, cbr);
        CloseHandle(locked);
        require(refused_replace && remoe::load_video_preferences(file) == quality,
                "Failed replacement damaged the last saved settings");
        std::cout << "Paired video preferences passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
