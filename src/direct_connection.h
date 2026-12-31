#pragma once
#include "webrtc_transport.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {
bool valid_direct_ip(std::string_view address);
// Numeric address or ASCII DNS name, without a scheme or a port.
bool valid_direct_address(std::string_view address);
bool valid_direct_key(std::string_view key) noexcept;
std::string load_direct_key_file(const std::string& path);

// Explicit opt-in. TLS 1.2 ECDHE-PSK authenticates the SDP/ICE exchange;
// no certificate bypass, external STUN, or anonymous session is used.
class DirectHostListener {
public:
    DirectHostListener(const std::string& bind_address, std::uint16_t port);
    ~DirectHostListener();
    DirectHostListener(const DirectHostListener&) = delete;
    DirectHostListener& operator=(const DirectHostListener&) = delete;

    // A fast, thread-safe stop predicate may be called by bootstrap callbacks.
    std::unique_ptr<WebRtcTransport> accept(
        const std::string& key, WebRtcTransport::Callbacks callbacks,
        std::function<bool()> stop_requested, std::vector<WebRtcTransport::VideoCodec> codecs);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::unique_ptr<WebRtcTransport> connect_direct(
    const std::string& address, std::uint16_t port, const std::string& key,
    WebRtcTransport::Callbacks callbacks, std::chrono::milliseconds timeout,
    std::vector<WebRtcTransport::VideoCodec> codecs);
} // namespace remoe
