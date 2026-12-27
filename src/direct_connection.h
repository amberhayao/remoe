#pragma once
#include "webrtc_tcp_bootstrap.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace remoe {
bool valid_direct_ip(std::string_view address);
// Client endpoint: numeric IP or ASCII DNS name (IDNs must use punycode).
bool valid_direct_address(std::string_view address);
bool valid_direct_key(std::string_view key) noexcept;
std::string load_direct_key_file(const std::string& path);

// Explicit opt-in direct mode. TLS 1.2 ECDHE-PSK authenticates/encrypts SDP/ICE;
// optional DNS resolution is separate from TLS: no SNI, certificate bypass,
// account or external STUN is involved.
class DirectHostListener {
public:
    DirectHostListener(const std::string& bind_address, std::uint16_t port);
    ~DirectHostListener();
    DirectHostListener(const DirectHostListener&) = delete;
    DirectHostListener& operator=(const DirectHostListener&) = delete;
    std::unique_ptr<WebRtcTransport> accept(
        const std::string& key, WebRtcTransport::Callbacks callbacks,
        std::function<bool()> stop_requested,
        VideoCodecs codec = WebRtcTransport::VideoCodec::AV1);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
std::unique_ptr<WebRtcTransport> connect_direct(
    const std::string& address, std::uint16_t port, const std::string& key,
    WebRtcTransport::Callbacks callbacks,
    std::chrono::milliseconds timeout = std::chrono::seconds(15),
    std::uint32_t audio_bitrate_bps = kDefaultOpusBitrate,
    VideoCodecs codecs = WebRtcTransport::VideoCodec::AV1);
} // namespace remoe
