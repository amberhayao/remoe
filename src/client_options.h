#pragma once

#include "protocol.h"
#include "video_preferences.h"
#include "webrtc_transport.h"

#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace remoe {

enum class ClientVideoMode { LowLatency, WeakNetwork };

constexpr const char* client_video_mode_name(ClientVideoMode mode) noexcept {
    return mode == ClientVideoMode::WeakNetwork ? "weak-network" : "low-latency";
}

struct ClientOptions : VideoPreferences {
    ClientVideoMode video_mode = ClientVideoMode::LowLatency;
    std::string signaling_url;
    std::string direct_host;
    std::uint16_t direct_port = 5000;
    std::string direct_key;
    std::string codec = "auto";
    bool receive_audio = false;
    bool files = false;
};

// Arguments exclude the executable name; nullopt requests the help screen.
std::optional<ClientOptions> parse_client_options(std::span<const char* const> args);
// The launcher retains the user's saved preferences, and applies CBR to a copy.
VideoPreferences session_video_preferences(VideoPreferences preferences, ClientVideoMode mode) noexcept;
protocol::ClientConfig make_client_config(const ClientOptions& options);
std::unique_ptr<WebRtcTransport> connect_client_transport(const ClientOptions& options,
    WebRtcTransport::Callbacks callbacks, std::chrono::milliseconds timeout = std::chrono::seconds(15),
    std::vector<WebRtcTransport::VideoCodec> codecs = {WebRtcTransport::VideoCodec::Av1});

struct ClientHostRate {
    std::uint32_t last_target_bps = 0;
    bool target_changed = false;

    // Initial telemetry only establishes a baseline. Even after a change has
    // been reported, v11 cannot tell us if the Host later stops adapting.
    bool observe(const protocol::StreamStatus& status, std::uint32_t ceiling_bps) noexcept;
};

} // namespace remoe
