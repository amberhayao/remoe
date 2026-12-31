#pragma once
#include "opus_bitrate.h"
#include <memory>
#include <span>
#include <vector>

namespace remoe {
class OpusAudioEncoder {
public:
    explicit OpusAudioEncoder(std::uint32_t bitrate_bps = kDefaultOpusBitrate);
    ~OpusAudioEncoder();
    OpusAudioEncoder(const OpusAudioEncoder&) = delete;
    OpusAudioEncoder& operator=(const OpusAudioEncoder&) = delete;

    // Interleaved 48 kHz stereo; one complete 20 ms packet per call.
    std::vector<std::uint8_t> encode(std::span<const float> stereo);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class OpusAudioDecoder {
public:
    OpusAudioDecoder();
    ~OpusAudioDecoder();
    OpusAudioDecoder(const OpusAudioDecoder&) = delete;
    OpusAudioDecoder& operator=(const OpusAudioDecoder&) = delete;
    // Empty packet invokes Opus packet-loss concealment for one 20 ms frame.
    std::vector<float> decode(std::span<const std::uint8_t> packet);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace remoe
