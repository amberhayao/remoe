#pragma once
#include "opus_bitrate.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace remoe {
using AudioLog = std::function<void(const char*)>;
// Run on a dedicated thread, only after local consent and an accepted peer audio track.
// Captures the default render endpoint with WASAPI loopback, never a microphone.
// Loss of run permission stops capture, including during idle periods and retries.
void capture_system_audio(std::stop_token stop, const std::function<bool()>& allowed,
    const std::function<void(std::span<const std::uint8_t>, std::uint64_t)>& send,
    const std::function<void(const char*)>& log, std::uint32_t bitrate_bps);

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
