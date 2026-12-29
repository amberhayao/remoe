#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace remoe::recorder {

inline constexpr std::uint32_t kFps = 30;
inline constexpr std::uint32_t kMaxSeconds = 300;
inline constexpr std::uint32_t kMaxDisplayIndex = 127;
inline constexpr std::wstring_view kUsage =
    L"remoe_recorder --output C:\\Videos\\capture.ivf --seconds 30 [--display 0]\n"
    L"本机 AV1 / IVF，仅视频。从窗口按下开始后才会录制。\n"
    L"要求固定本地驱动器上的新 .ivf 文件，时长 1–300 秒。";

struct Options {
    std::wstring output;
    std::uint32_t seconds = 0;
    std::uint32_t display_index = 0;
};

enum class Action { Help, Confirm, Error };
struct Parsed {
    Action action;
    Options options{};
    std::wstring_view error{};
};

inline bool parse_decimal(std::wstring_view text, std::uint32_t max, std::uint32_t& result) {
    if (text.empty() || text.size() > 3) return false;
    std::uint32_t value = 0;
    for (wchar_t c : text) {
        if (c < L'0' || c > L'9') return false;
        value = value * 10u + static_cast<std::uint32_t>(c - L'0');
    }
    if (value > max) return false;
    result = value;
    return true;
}

constexpr wchar_t ascii_upper(wchar_t c) {
    return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
}

inline bool valid_component(std::wstring_view part) {
    if (part.empty() || part.back() == L'.' || part.back() == L' ') return false;
    for (wchar_t c : part) {
        if (c < 32 || std::wstring_view{L"<>:\"|?*"}.find(c) != std::wstring_view::npos) return false;
    }
    // Win32 also treats device names with extensions (e.g. NUL.ivf) as devices.
    auto stem = part.substr(0, part.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') stem.remove_suffix(1);
    if (stem.size() < 3 || stem.size() > 7) return true;
    std::wstring name(stem);
    for (auto& c : name) c = ascii_upper(c);
    if (name == L"CON" || name == L"PRN" || name == L"AUX" || name == L"NUL" ||
        name == L"CONIN$" || name == L"CONOUT$") return false;
    return name.size() != 4 || !(name.starts_with(L"COM") || name.starts_with(L"LPT")) ||
           std::wstring_view{L"0123456789¹²³"}.find(name.back()) == std::wstring_view::npos;
}

// Lexical checks only. The Windows writer separately verifies local volume and creates atomically.
inline bool normalise_output(std::wstring& path) {
    if (path.size() < 8 || path.size() > 259) return false;
    for (auto& c : path) if (c == L'/') c = L'\\';
    const wchar_t drive = ascii_upper(path[0]);
    if (drive < L'A' || drive > L'Z' || path[1] != L':' || path[2] != L'\\') return false;
    for (std::size_t pos = 3;;) {
        const auto sep = path.find(L'\\', pos);
        const auto part = std::wstring_view{path}.substr(pos, sep == path.npos ? sep : sep - pos);
        if (!valid_component(part)) return false;
        if (sep == path.npos) {
            if (part.size() <= 4 || part[part.size() - 4] != L'.' ||
                ascii_upper(part[part.size() - 3]) != L'I' ||
                ascii_upper(part[part.size() - 2]) != L'V' || ascii_upper(part.back()) != L'F') {
                return false;
            }
            break;
        }
        pos = sep + 1;
    }
    path[0] = drive;
    return true;
}

inline Parsed parse(std::span<const std::wstring_view> args) {
    if (args.empty() || (args.size() == 1 && args.front() == L"--help")) return {Action::Help};
    Options options{};
    bool has_display = false;
    for (std::size_t i = 0; i < args.size();) {
        const auto key = args[i++];
        if (i == args.size()) return {Action::Error, {}, L"参数缺少值。"};
        const auto value = args[i++];
        if (key == L"--output" && options.output.empty()) {
            options.output = value;
            if (!normalise_output(options.output)) {
                return {Action::Error, {}, L"输出必须是固定本地驱动器上的新 .ivf 文件的绝对路径。"};
            }
        } else if (key == L"--seconds" && options.seconds == 0) {
            if (!parse_decimal(value, kMaxSeconds, options.seconds) || options.seconds == 0) {
                return {Action::Error, {}, L"录制时长必须是 1–300 秒的整数。"};
            }
        } else if (key == L"--display" && !has_display) {
            if (!parse_decimal(value, kMaxDisplayIndex, options.display_index)) {
                return {Action::Error, {}, L"显示输出编号必须是 0–127 的整数。"};
            }
            has_display = true;
        } else {
            return {Action::Error, {}, L"未知或重复参数。"};
        }
    }
    if (options.output.empty() || options.seconds == 0) {
        return {Action::Error, {}, L"必须指定 --output 和 --seconds。"};
    }
    return {Action::Confirm, options};
}

inline constexpr std::size_t kIvfCountOffset = 24;

template <std::size_t N>
constexpr auto little_endian(std::uint64_t value) {
    std::array<std::uint8_t, N> bytes{};
    for (auto& byte : bytes) {
        byte = static_cast<std::uint8_t>(value & 0xFFu);
        value >>= 8;
    }
    return bytes;
}

constexpr auto ivf_header(std::uint16_t width, std::uint16_t height) {
    std::array<std::uint8_t, 32> bytes{'D', 'K', 'I', 'F', 0, 0, 32, 0, 'A', 'V', '0', '1'};
    const auto w = little_endian<2>(width);
    const auto h = little_endian<2>(height);
    const auto rate = little_endian<4>(kFps);
    for (std::size_t i = 0; i < w.size(); ++i) { bytes[12 + i] = w[i]; bytes[14 + i] = h[i]; }
    for (std::size_t i = 0; i < rate.size(); ++i) bytes[16 + i] = rate[i];
    bytes[20] = 1;
    return bytes;
}

constexpr auto ivf_frame_header(std::uint32_t size, std::uint64_t tick) {
    std::array<std::uint8_t, 12> bytes{};
    const auto s = little_endian<4>(size);
    const auto t = little_endian<8>(tick);
    for (std::size_t i = 0; i < s.size(); ++i) bytes[i] = s[i];
    for (std::size_t i = 0; i < t.size(); ++i) bytes[s.size() + i] = t[i];
    return bytes;
}

} // namespace remoe::recorder
