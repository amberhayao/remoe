#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>

namespace remoe {

class WebRtcTransport;

// Owner thread starts a negotiated, open control channel and stops this session
// before destroying the transport. Keep this object alive until callbacks stop.
class NativeFileSession {
public:
    NativeFileSession();
    ~NativeFileSession();
    NativeFileSession(const NativeFileSession&) = delete;
    NativeFileSession& operator=(const NativeFileSession&) = delete;

    void start(WebRtcTransport& transport);
    void receive(std::span<const std::uint8_t> message);
    void stop();

private:
    struct Impl;
    std::mutex mutex_;
    std::unique_ptr<Impl> impl_;
};

} // namespace remoe
