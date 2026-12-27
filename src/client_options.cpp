#include "client_options.h"

#include "direct_connection.h"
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
        else if (argument == "--host") options.direct_host = value;
        else if (argument == "--port") options.direct_port = static_cast<std::uint16_t>(parse_u32(value, argument, 1, 65535));
        else if (argument == "--direct-key-file") options.direct_key = load_direct_key_file(std::string(value));
        else throw std::runtime_error("unknown client option; see --help");
    }
    (void)make_client_config(options); // Validate the rate-control combination before connecting.
    if (!options.direct_host.empty()) {
        if (!options.signaling_url.empty()) throw std::runtime_error("--host cannot be combined with --signal-url");
        if (!valid_direct_address(options.direct_host)) throw std::runtime_error("--host must be an IP address or DNS name (without scheme/port)");
        if (!valid_direct_key(options.direct_key)) throw std::runtime_error("--host requires --direct-key-file");
    } else if (!options.direct_key.empty() || options.direct_port != 5000) {
        throw std::runtime_error("--port/--direct-key-file require --host");
    }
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
    if (options.clipboard_files) request.flags |= protocol::kClientClipboardFile;
    return request;
}

std::unique_ptr<WebRtcTransport> connect_client_transport(const ClientOptions& options,
                                                         WebRtcTransport::Callbacks callbacks) {
    if (!options.receive_audio) callbacks.on_audio_frame = {};
    if (options.video_mode == ClientVideoMode::WeakNetwork) {
        // Both callbacks opt the offerer into a video DataChannel. Leave the
        // RTP track, the control DataChannel and independent Opus untouched.
        callbacks.on_video_binary = {};
        callbacks.on_video_data_open = {};
    }
    constexpr auto timeout = std::chrono::seconds(15);
    const auto audio_bitrate_bps = options.audio_bitrate_kbps * 1000;
    if (!options.direct_host.empty()) {
        return connect_direct(options.direct_host, options.direct_port, options.direct_key,
                              std::move(callbacks), timeout, audio_bitrate_bps);
    }
    return establish_webrtc_over_websocket(WebRtcTransport::Role::Offerer, options.signaling_url,
        std::move(callbacks), timeout, {}, {}, WebRtcTransport::VideoCodec::AV1, audio_bitrate_bps);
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
