#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace remoe::recorder {

constexpr unsigned ivf_fps = 30;
constexpr unsigned max_seconds = 300;
constexpr unsigned max_display = 127;
constexpr unsigned ivf_count_offset = 24;

struct IvfOptions {
    std::wstring output;
    unsigned seconds = 0;
    unsigned display = 0;
};

inline std::optional<unsigned> decimal(std::wstring_view text, unsigned max) {
    if (text.empty() || text.size() > 3) return std::nullopt;
    unsigned number = 0;
    for (auto c : text) {
        if (c < L'0' || c > L'9') return std::nullopt;
        number = number * 10 + static_cast<unsigned>(c - L'0');
    }
    return number <= max ? std::optional{number} : std::nullopt;
}

constexpr wchar_t ascii_upper(wchar_t c) {
    return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
}

inline bool normalise_ivf_path(std::wstring& path) {
    if (path.size() < 8 || path.size() > 259) return false;
    for (auto& c : path) if (c == L'/') c = L'\\';
    const wchar_t drive = ascii_upper(path.front());
    if (drive < L'A' || drive > L'Z' || path[1] != L':' || path[2] != L'\\') return false;
    for (std::size_t begin = 3;;) {
        const auto end = path.find(L'\\', begin);
        const auto component = std::wstring_view(path).substr(begin, end == path.npos ? end : end - begin);
        if (component.empty() || component.back() == L'.' || component.back() == L' ') return false;
        for (auto c : component) {
            if (c < 32 || std::wstring_view(L"<>:\"|?*").find(c) != path.npos) return false;
        }
        // Win32 treats names such as NUL.ivf and LPT².ivf as devices.
        auto stem = component.substr(0, component.find(L'.'));
        while (!stem.empty() && stem.back() == L' ') stem.remove_suffix(1);
        std::wstring name(stem);
        for (auto& c : name) c = ascii_upper(c);
        if (name == L"CON" || name == L"PRN" || name == L"AUX" || name == L"NUL" ||
            name == L"CONIN$" || name == L"CONOUT$" ||
            (name.size() == 4 && (name.starts_with(L"COM") || name.starts_with(L"LPT")) &&
             std::wstring_view(L"0123456789¹²³").find(name.back()) != path.npos)) return false;
        if (end == path.npos) {
            if (component.size() <= 4 || component[component.size() - 4] != L'.' ||
                ascii_upper(component[component.size() - 3]) != L'I' ||
                ascii_upper(component[component.size() - 2]) != L'V' || ascii_upper(component.back()) != L'F') return false;
            break;
        }
        begin = end + 1;
    }
    path.front() = drive;
    return true;
}

enum class Launch { Mp4Window, Mp4Timed, IvfWindow, Help, Invalid };
struct LaunchOptions {
    Launch mode;
    IvfOptions ivf{};
};

inline bool is_ivf_option(std::wstring_view key) {
    return key == L"--output" || key == L"--seconds" || key == L"--display";
}

inline LaunchOptions parse_launch(std::span<const std::wstring_view> args) {
    if (args.size() == 3 && args.front() == L"--record-seconds") return {Launch::Mp4Timed};
    if (args.size() == 1 && args.front() == L"--help") return {Launch::Help};
    bool ivf = false;
    for (auto arg : args) ivf |= is_ivf_option(arg);
    if (!ivf) return {Launch::Mp4Window};

    IvfOptions options;
    bool has_display = false;
    if (args.size() % 2) return {Launch::Invalid};
    for (std::size_t i = 0; i < args.size(); i += 2) {
        const auto key = args[i], value = args[i + 1];
        if (key == L"--output" && options.output.empty()) {
            options.output = value;
            if (!normalise_ivf_path(options.output)) return {Launch::Invalid};
        } else if (key == L"--seconds" && options.seconds == 0) {
            options.seconds = decimal(value, max_seconds).value_or(0);
            if (!options.seconds) return {Launch::Invalid};
        } else if (key == L"--display" && !has_display) {
            const auto parsed = decimal(value, max_display);
            if (!parsed) return {Launch::Invalid};
            options.display = *parsed;
            has_display = true;
        } else return {Launch::Invalid};
    }
    if (options.output.empty() || !options.seconds) return {Launch::Invalid};
    return {Launch::IvfWindow, std::move(options)};
}

constexpr std::uint64_t ivf_tick(std::uint64_t elapsed_ns) {
    return elapsed_ns * ivf_fps / 1'000'000'000u;
}

constexpr std::uint64_t tick_deadline(std::uint64_t tick, unsigned fps) {
    return (tick * 1'000'000'000u + fps - 1u) / fps;
}

// IVF integers, including frame sizes and timestamps, are little endian.
constexpr void put_le(std::span<std::uint8_t> bytes, std::uint64_t value) {
    for (auto& byte : bytes) { byte = static_cast<std::uint8_t>(value); value >>= 8; }
}

constexpr auto ivf_header(unsigned width, unsigned height, unsigned fps) {
    std::array<std::uint8_t, 32> bytes{'D', 'K', 'I', 'F', 0, 0, 32, 0, 'A', 'V', '0', '1'};
    const std::span data(bytes);
    put_le(data.subspan(12, 2), width);
    put_le(data.subspan(14, 2), height);
    put_le(data.subspan(16, 4), fps);
    bytes[20] = 1;
    return bytes;
}

constexpr auto ivf_frame_header(std::uint32_t size, std::uint64_t tick) {
    std::array<std::uint8_t, 12> bytes{};
    const std::span data(bytes);
    put_le(data.first(4), size);
    put_le(data.subspan(4), tick);
    return bytes;
}

} // namespace remoe::recorder
