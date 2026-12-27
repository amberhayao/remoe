#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace remoe {

inline std::uint32_t h264_profile_level_id(std::span<const std::uint8_t> sequence) noexcept {
    const auto read_sps = [](std::span<const std::uint8_t> nal) -> std::uint32_t {
        if (nal.size() < 4 || (nal[0] & 0x1fu) != 7) return 0;
        return (std::uint32_t{nal[1]} << 16) | (std::uint32_t{nal[2]} << 8) | nal[3];
    };
    if (const auto profile = read_sps(sequence)) return profile;
    for (std::size_t i = 0; i + 6 < sequence.size(); ++i) {
        if (sequence[i] || sequence[i + 1] || sequence[i + 2] != 1) continue;
        if (const auto profile = read_sps(sequence.subspan(i + 3))) return profile;
    }
    return 0;
}

inline bool h264_constrained_baseline(std::uint32_t profile_level_id) noexcept {
    return (profile_level_id & 0xff4000u) == 0x424000u;
}

} // namespace remoe
