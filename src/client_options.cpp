#include "client_options.h"

#if REMOE_ENABLE_PAIRED_DIRECT
#include "direct_connection.h"
#endif
#include "webrtc_websocket_signaling.h"

#include <chrono>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace remoe {
namespace {
std::uint32_t parse_u32(std::string_view text, std::string_view name,
                        std::uint32_t minimum, std::uint32_t maximum) {
    std::size_t used = 0;
    unsigned long value = 0;
    try {
        value = std::stoul(std::string(text), &used, 10);
    } catch (...) {
        throw std::runtime_error("invalid value for " + std::string(name));
    }
    if (used != text.size() || value < minimum || value > maximum) {
        throw std::runtime_error("value for " + std::string(name) + " is out of range");
    }
    return static_cast<std::uint32_t>(value);
}
} // namespace

std::optional<ClientOptions> parse_client_options(std::span<const char* const> args) {
    ClientOptions options;
#if REMOE_ENABLE_PAIRED_DIRECT
    std::string direct_key_path;
    bool direct_port_requested = false;
#endif
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view argument(args[i]);
        if (argument == "--help" || argument == "-h") return std::nullopt;
        if (i + 1 >= args.size()) throw std::runtime_error("missing value for client option");
        const std::string_view value(args[++i]);
        if (argument == "--fps") {
            options.fps = parse_u32(value, argument, 1, 240);
        } else if (argument == "--bitrate") {
            options.bitrate_mbps = parse_u32(value, argument, 1, 1000);
        } else if (argument == "--audio-bitrate") {
            options.audio_bitrate_kbps = parse_u32(value, argument, 6, 510);
            options.receive_audio = true;
        } else if (argument == "--quality") {
            options.quality = parse_u32(value, argument, 1, 51);
            options.fixed_quality = true;
        } else if (argument == "--scale") {
            options.scale_percent = parse_u32(value, argument, 10, 100);
        } else if (argument == "--video-mode") {
            if (value == "low-latency") options.video_mode = ClientVideoMode::LowLatency;
            else if (value == "weak-network") options.video_mode = ClientVideoMode::WeakNetwork;
            else throw std::runtime_error("--video-mode must be low-latency or weak-network");
        } else if (argument == "--signal-url") options.signaling_url = value;
        else if (argument == "--codec") options.codec = value;
        else if (argument == "--file-clipboard") {
            if (value != "on" && value != "off") throw std::runtime_error("--file-clipboard must be on or off");
            options.files = value == "on";
        }
#if REMOE_ENABLE_PAIRED_DIRECT
        else if (argument == "--host") {
            if (value.empty()) throw std::runtime_error("--host requires an IP address or DNS name");
            options.direct_host = value;
        }
        else if (argument == "--port") {
            options.direct_port = static_cast<std::uint16_t>(parse_u32(value, argument, 1, 65535));
            direct_port_requested = true;
        } else if (argument == "--direct-key-file") {
            if (value.empty()) throw std::runtime_error("Missing direct key file path");
            direct_key_path = value;
        }
#endif
        else throw std::runtime_error("unknown client option; see --help");
    }
    (void)make_client_config(options); // Validate the rate-control combination before connecting.
#if REMOE_ENABLE_PAIRED_DIRECT
    if (!options.direct_host.empty()) {
        if (!options.signaling_url.empty()) throw std::runtime_error("--host cannot be combined with --signal-url");
        if (!valid_direct_address(options.direct_host)) throw std::runtime_error("--host must be an IP address or DNS name (without scheme/port)");
        if (direct_key_path.empty()) throw std::runtime_error("--host requires --direct-key-file");
        options.direct_key = load_direct_key_file(direct_key_path);
    } else if (!direct_key_path.empty() || direct_port_requested) {
        throw std::runtime_error("--port/--direct-key-file require --host");
    }
#endif
    return options;
}

VideoPreferences session_video_preferences(VideoPreferences preferences, ClientVideoMode mode) noexcept {
    if (mode == ClientVideoMode::WeakNetwork) preferences.fixed_quality = false;
    return preferences;
}

protocol::ClientConfig make_client_config(const ClientOptions& options) {
    const bool weak_network = options.video_mode == ClientVideoMode::WeakNetwork;
    if (weak_network && options.fixed_quality) {
        throw std::runtime_error("--quality cannot be used with --video-mode weak-network (CBR only)");
    }
    protocol::ClientConfig request;
    request.fps_num = options.fps;
    request.bitrate_bps = options.bitrate_mbps * 1'000'000u;
    request.rate_control = options.fixed_quality ? protocol::VideoRateControl::FixedQuality
                                                 : protocol::VideoRateControl::Cbr;
    request.quality = options.fixed_quality ? options.quality : 0;
    request.scale_percent = options.scale_percent;
    request.flags = protocol::kClientClipboardText |
        (weak_network ? protocol::kClientStreamStatus : protocol::kClientLowLatencyVideo);
    return request;
}

std::unique_ptr<WebRtcTransport> connect_client_transport(const ClientOptions& options,
    WebRtcTransport::Callbacks callbacks, std::chrono::milliseconds timeout,
    std::vector<WebRtcTransport::VideoCodec> codecs) {
    if (options.video_mode == ClientVideoMode::WeakNetwork) {
        // Both callbacks opt the offerer into a video DataChannel. Leave the
        // RTP track, the control DataChannel and independent Opus untouched.
        callbacks.on_video_binary = {};
        callbacks.on_video_data_open = {};
    }
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    if (options.receive_audio) callbacks.receive_audio_bitrate_bps = options.audio_bitrate_kbps * 1000;
#endif
#if REMOE_ENABLE_PAIRED_DIRECT
    if (!options.direct_host.empty()) {
        return connect_direct(options.direct_host, options.direct_port, options.direct_key,
                              std::move(callbacks), timeout, std::move(codecs));
    }
#endif
    return establish_webrtc_over_websocket(WebRtcTransport::Role::Offerer, options.signaling_url,
        std::move(callbacks), timeout, {}, {}, std::move(codecs));
}

bool ClientHostRate::observe(const protocol::StreamStatus& status, std::uint32_t ceiling_bps) noexcept {
    if (status.magic != protocol::kStreamStatusMagic || status.version != protocol::kVersion ||
        status.header_size != sizeof(status) || status.media_bitrate_bps == 0 ||
        status.media_bitrate_bps > ceiling_bps || status.pacing_bitrate_bps == 0) return false;
    if (last_target_bps && last_target_bps != status.media_bitrate_bps) target_changed = true;
    last_target_bps = status.media_bitrate_bps;
    return true;
}

} // namespace remoe
