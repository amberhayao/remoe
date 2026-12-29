#pragma once
#include "opus_bitrate.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <vector>
namespace remoe {
using AudioLog = std::function<void(const char*)>;
// Runs on its own COM MTA thread. Device failures retry without ending video.
void capture_system_audio(std::stop_token stop,
    std::function<bool(std::vector<std::uint8_t>, std::uint64_t)> send, AudioLog log,
    std::uint32_t bitrate_bps = kDefaultOpusBitrate, std::function<bool()> active = {});
class AudioPlayback {
public:
    explicit AudioPlayback(AudioLog log);
    ~AudioPlayback();
    AudioPlayback(const AudioPlayback&) = delete;
    AudioPlayback& operator=(const AudioPlayback&) = delete;
    // Fast bounded enqueue, safe on libdatachannel worker threads.
    void enqueue(std::vector<std::uint8_t> packet, std::uint32_t timestamp);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace remoe
