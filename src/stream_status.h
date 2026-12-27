#pragma once

#include "protocol.h"

#include <cstring>
#include <optional>
#include <span>

namespace remoe::protocol {

struct DecodedStreamStatus {
    StreamStatus rate; // Normalized to v11 for the existing rate consumer.
    std::uint32_t encode_time_us = 0;
};

inline std::optional<DecodedStreamStatus> decode_stream_status(
    std::span<const std::uint8_t> data, bool v12_agreed) noexcept {
    const bool extended = data.size() == sizeof(StreamStatusV12);
    if (!extended && data.size() != sizeof(StreamStatus)) return std::nullopt;
    DecodedStreamStatus result;
    std::memcpy(&result.rate, data.data(), sizeof(result.rate));
    if (result.rate.magic != kStreamStatusMagic || result.rate.header_size != data.size() ||
        (result.rate.version != kVersion &&
         !(extended && v12_agreed && result.rate.version == kStreamStatusV12Version))) {
        return std::nullopt;
    }
    // A historical custom host appended the same field while retaining v11.
    // Accept that wire format for reading only; never send it to a v11 peer.
    if (extended) {
        std::memcpy(&result.encode_time_us, data.data() + offsetof(StreamStatusV12, encode_time_us),
                    sizeof(result.encode_time_us));
    }
    result.rate.version = kVersion;
    result.rate.header_size = sizeof(StreamStatus);
    return result;
}

} // namespace remoe::protocol
