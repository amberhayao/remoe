#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace remoe {

// NV12/P010 contain full-width interleaved chroma rows at half the luma height.
// The source luma plane may end before the even-height D3D11 storage does.
inline bool copy_video_yuv420(std::span<const std::uint8_t> source, std::size_t source_pitch,
                              std::span<std::uint8_t> destination, std::size_t destination_pitch,
                              std::size_t row_bytes, std::size_t luma_rows) noexcept {
    if (row_bytes == 0 || luma_rows == 0 || source_pitch < row_bytes ||
        destination_pitch < row_bytes) return false;
    const std::size_t uv_rows = luma_rows / 2 + luma_rows % 2;
    if (luma_rows > source.size() / source_pitch ||
        luma_rows >= destination.size() / destination_pitch) return false;
    const std::size_t destination_luma_rows = luma_rows + luma_rows % 2;
    if (uv_rows > source.size() / source_pitch - luma_rows ||
        uv_rows > destination.size() / destination_pitch - destination_luma_rows) return false;

    for (std::size_t row = 0; row < luma_rows; ++row) {
        std::memcpy(destination.data() + row * destination_pitch,
                    source.data() + row * source_pitch, row_bytes);
    }
    if (luma_rows != destination_luma_rows) {
        std::memcpy(destination.data() + luma_rows * destination_pitch,
                    source.data() + (luma_rows - 1) * source_pitch, row_bytes);
    }
    for (std::size_t row = 0; row < uv_rows; ++row) {
        std::memcpy(destination.data() + (destination_luma_rows + row) * destination_pitch,
                    source.data() + (luma_rows + row) * source_pitch, row_bytes);
    }
    return true;
}

} // namespace remoe
