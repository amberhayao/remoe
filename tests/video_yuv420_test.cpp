#include "video_yuv420.h"

#include <array>
#include <iostream>

int main() {
    // A padded source and a different D3D row pitch. Chroma must follow all luma rows.
    constexpr std::array<std::uint8_t, 18> nv12{
        1, 2, 3, 4, 90, 90,
        5, 6, 7, 8, 90, 90,
        9, 10, 11, 12, 90, 90,
    };
    std::array<std::uint8_t, 24> destination{};
    constexpr std::array<std::uint8_t, 24> expected{
        1, 2, 3, 4, 0, 0, 0, 0,
        5, 6, 7, 8, 0, 0, 0, 0,
        9, 10, 11, 12, 0, 0, 0, 0,
    };
    if (!remoe::copy_video_yuv420(nv12, 6, destination, 8, 4, 2) || destination != expected) {
        std::cerr << "NV12 row pitch or plane offset mismatch" << std::endl;
        return 1;
    }

    // P010, two bytes per sample and an odd visible height. Preserve both bytes and
    // keep UV after the padded texture height (not the source height).
    constexpr std::array<std::uint8_t, 20> p010{
        0x40, 0xa1, 0x80, 0xa2,
        0xc0, 0xb1, 0x00, 0xb2,
        0x40, 0xc1, 0x80, 0xc2,
        0x80, 0xd1, 0x40, 0xd2,
        0x00, 0xe1, 0xc0, 0xe2,
    };
    std::array<std::uint8_t, 24> odd_destination{};
    constexpr std::array<std::uint8_t, 24> odd_expected{
        0x40, 0xa1, 0x80, 0xa2,
        0xc0, 0xb1, 0x00, 0xb2,
        0x40, 0xc1, 0x80, 0xc2,
        0x40, 0xc1, 0x80, 0xc2,
        0x80, 0xd1, 0x40, 0xd2,
        0x00, 0xe1, 0xc0, 0xe2,
    };
    if (!remoe::copy_video_yuv420(p010, 4, odd_destination, 4, 4, 3) ||
        odd_destination != odd_expected) {
        std::cerr << "P010 bytes or padded luma offset mismatch" << std::endl;
        return 1;
    }

    if (remoe::copy_video_yuv420(std::span(nv12).first(17), 6, destination, 8, 4, 2) ||
        remoe::copy_video_yuv420(nv12, 6, std::span(destination).first(23), 8, 4, 2) ||
        remoe::copy_video_yuv420(nv12, 3, destination, 8, 4, 2) ||
        remoe::copy_video_yuv420(nv12, 6, destination, 3, 4, 2) ||
        destination != expected) {
        std::cerr << "Invalid layout must be rejected without writing" << std::endl;
        return 1;
    }
    return 0;
}
