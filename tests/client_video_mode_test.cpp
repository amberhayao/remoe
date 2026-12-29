#include "client_options.h"
#include "h264_profile.h"
#include "client_input_sender.h"
#include "direct_connection.h"
#include "opus_audio.h"
#include "video_chunk_assembler.h"
#include "webrtc_websocket_signaling.h"

#include <Windows.h>
#include <juice/juice.h>
#include <rtc/rtc.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <initializer_list>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using remoe::ClientVideoMode;
using remoe::WebRtcTransport;
namespace protocol = remoe::protocol;

void require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

remoe::ClientOptions parse(std::initializer_list<const char*> args) {
    return remoe::parse_client_options({args.begin(), args.size()}).value();
}

void test_modes() {
    constexpr auto clipboard = protocol::kClientClipboardFile | protocol::kClientClipboardText;
    const auto defaults = parse({});
    const auto default_request = remoe::make_client_config(defaults);
    require(defaults.video_mode == ClientVideoMode::LowLatency && defaults.audio_bitrate_kbps == 96 &&
            defaults.receive_audio && defaults.clipboard_files &&
            default_request.flags == (clipboard | protocol::kClientLowLatencyVideo) &&
            default_request.rate_control == protocol::VideoRateControl::Cbr &&
            default_request.quality == 0 && default_request.bitrate_bps == 20'000'000 &&
            default_request.fps_num == 60 && default_request.scale_percent == 100,
            "Default behavior changed");
    const auto saved = parse({"--video-mode", "low-latency", "--quality", "19", "--bitrate", "12"});
    const auto fixed = remoe::make_client_config(saved);
    require(fixed.flags == default_request.flags && fixed.quality == 19 &&
            fixed.rate_control == protocol::VideoRateControl::FixedQuality, "Low-latency fixed quality changed");

    auto launch_session = saved;
    launch_session.video_mode = ClientVideoMode::WeakNetwork;
    static_cast<remoe::VideoPreferences&>(launch_session) =
        remoe::session_video_preferences(saved, launch_session.video_mode);
    const auto weak = remoe::make_client_config(launch_session);
    const auto cli = parse({"--video-mode", "weak-network", "--bitrate", "12"});
    const auto cli_request = remoe::make_client_config(cli);
    require(weak.flags == (clipboard | protocol::kClientStreamStatus) && weak.flags == cli_request.flags &&
            weak.rate_control == protocol::VideoRateControl::Cbr && weak.rate_control == cli_request.rate_control &&
            weak.quality == 0 && cli_request.quality == 0 &&
            weak.bitrate_bps == 12'000'000 && weak.bitrate_bps == cli_request.bitrate_bps &&
            saved.fixed_quality && saved.quality == 19 && launch_session.quality == 19,
            "Weak network must use CBR and preserve saved preferences");
    launch_session.clipboard_files = false;
    launch_session.receive_audio = false;
    const auto private_weak = remoe::make_client_config(launch_session);
    require(private_weak.flags == (protocol::kClientClipboardText | protocol::kClientStreamStatus) &&
            private_weak.rate_control == protocol::VideoRateControl::Cbr,
            "Disabling file clipboard changed text clipboard or the video mode");
    launch_session.video_mode = ClientVideoMode::LowLatency;
    static_cast<remoe::VideoPreferences&>(launch_session) =
        remoe::session_video_preferences(saved, launch_session.video_mode);
    const auto back_to_fixed = remoe::make_client_config(launch_session);
    require(back_to_fixed.flags == (protocol::kClientClipboardText | protocol::kClientLowLatencyVideo) &&
            back_to_fixed.rate_control == protocol::VideoRateControl::FixedQuality && back_to_fixed.quality == 19,
            "Returning from weak network lost the saved fixed quality");
    auto rejects = [](std::initializer_list<const char*> args, std::string_view reason) {
        try { (void)parse(args); }
        catch (const std::runtime_error& e) { return std::string_view(e.what()).find(reason) != std::string_view::npos; }
        return false;
    };
    require(rejects({"--video-mode", "weak-network", "--quality", "23"}, "CBR only") &&
            rejects({"--quality", "23", "--video-mode", "weak-network"}, "CBR only") &&
            rejects({"--video-mode", "rtp"}, "must be low-latency or weak-network"),
            "Invalid mode or conflict accepted");
    using Codec = remoe::VideoCodec;
    using Preference = remoe::ClientCodecPreference;
    const std::array decodable{Codec::H264, Codec::AV1, Codec::H265};
    require(remoe::client_video_codecs(Preference::Automatic, decodable).candidates ==
                std::vector{Codec::AV1, Codec::H265, Codec::H264}, "Unexpected auto codec order");
    require(parse({"--video-mode", "weak-network", "--video-codec", "h265"}).codec_preference == Preference::H265 &&
            remoe::client_video_codecs(Preference::H265, decodable).candidates ==
                std::vector{Codec::H265, Codec::AV1, Codec::H264}, "Requested codec not first with fallback");
    require(!remoe::client_video_codecs(Preference::Legacy, {}).candidates &&
            remoe::client_video_codecs(Preference::Legacy, {}).legacy == Codec::AV1, "Legacy codec changed");
    require(rejects({"--video-codec", "h264"}, "requires --video-mode weak-network"), "Codec accepted in DataChannel mode");
    bool unavailable = false;
    try { (void)remoe::client_video_codecs(Preference::H265, std::array{Codec::AV1}); }
    catch (const std::runtime_error&) { unavailable = true; }
    require(unavailable, "Undecodable preferred codec accepted");
}

void test_host_rate() {
    remoe::ClientHostRate rate;
    protocol::StreamStatus status;
    require(!rate.observe(status, 20'000'000) && !rate.target_changed, "Missing target confirmed adaptation");
    status.media_bitrate_bps = 20'000'000;
    status.pacing_bitrate_bps = 40'000'000;
    require(rate.observe(status, 20'000'000) && !rate.target_changed && rate.last_target_bps == 20'000'000,
            "Initial target should not confirm adaptation");
    status.pacing_bitrate_bps = 30'000'000;
    require(rate.observe(status, 20'000'000) && !rate.target_changed, "Pacer change is not an encoder change");
    status.media_bitrate_bps = 4'000'000;
    --status.version;
    require(!rate.observe(status, 20'000'000) && !rate.target_changed && rate.last_target_bps == 20'000'000,
            "Invalid telemetry changed the observed target");
    ++status.version;
    require(rate.observe(status, 20'000'000) && rate.target_changed && rate.last_target_bps == 4'000'000,
            "A Host-reported encoder change was not recognized");
    status.media_bitrate_bps = 20'000'001;
    require(!rate.observe(status, 20'000'000) && rate.last_target_bps == 4'000'000, "Over-ceiling target accepted");
}

// Test rendezvous only. No deployed account/Host data or external URLs.
class LoopbackSignaling {
public:
    LoopbackSignaling() : server_(rtc::WebSocketServer::Configuration{.port = 0, .bindAddress = "127.0.0.1"}) {
        std::weak_ptr<Peers> weak = peers_;
        server_.onClient([weak](const auto& socket) {
            const auto peers = weak.lock();
            if (!peers) return;
            std::size_t slot;
            {
                std::lock_guard lock(peers->mutex);
                if (peers->count == peers->socket.size()) return;
                slot = peers->count++;
                peers->socket[slot] = socket;
            }
            socket->onMessage([weak, slot](rtc::message_variant message) {
                if (const auto peers = weak.lock()) {
                    std::lock_guard lock(peers->mutex);
                    const auto target = 1 - slot;
                    if (peers->registered[target]) peers->socket[target]->send(std::move(message));
                    else peers->pending[target].push_back(std::move(message));
                }
            });
            auto register_peer = [weak, slot] {
                if (const auto peers = weak.lock()) {
                    std::lock_guard lock(peers->mutex);
                    if (peers->registered[slot]) return;
                    const auto& peer = peers->socket[slot];
                    peer->send(std::string("registered"));
                    peers->registered[slot] = true;
                    // The offerer may start sending before the answerer's
                    // WebSocket is registered; keep the original byte order.
                    for (auto& message : peers->pending[slot]) peer->send(std::move(message));
                    peers->pending[slot].clear();
                }
            };
            socket->onOpen(register_peer);
            if (socket->isOpen()) register_peer();
        });
    }
    std::string url() const { return "ws://127.0.0.1:" + std::to_string(server_.port()) + "/signal"; }

private:
    struct Peers {
        std::mutex mutex;
        std::array<std::shared_ptr<rtc::WebSocket>, 2> socket;
        std::array<bool, 2> registered{};
        std::array<std::vector<rtc::message_variant>, 2> pending;
        std::size_t count = 0;
    };
    std::shared_ptr<Peers> peers_ = std::make_shared<Peers>();
    rtc::WebSocketServer server_;
};

void wait_for(auto&& predicate, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!predicate()) {
        require(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(5ms);
    }
}

auto bytes(const auto& object) {
    return std::span(reinterpret_cast<const std::uint8_t*>(&object), sizeof(object));
}

void test_transport(const remoe::ClientOptions& options, unsigned frame_count, auto accept_host) {
    const bool weak = options.video_mode == ClientVideoMode::WeakNetwork;
    struct Seen {
        std::mutex mutex;
        std::vector<std::uint8_t> frame, audio;
        protocol::ClientConfig config{};
        int rtp_frames = 0, data_frames = 0;
        bool key = false, got_config = false, keyboard = false, control_key_request = false;
        std::atomic_bool pli{false}, remote_closed{false};
        std::atomic_bool receiver_report{false};
        std::atomic_uint delivery_reports{0}, last_input{0};
        remoe::VideoChunkAssembler assembler;
    };
    const auto seen = std::make_shared<Seen>();
    WebRtcTransport::Callbacks host_callbacks;
    host_callbacks.on_binary = [seen](auto message) {
        std::lock_guard lock(seen->mutex);
        if (message.size() == sizeof(protocol::ClientConfig)) {
            std::memcpy(&seen->config, message.data(), message.size());
            seen->got_config = seen->config.magic == protocol::kClientConfigMagic;
        } else if (message.size() == sizeof(protocol::InputEvent)) {
            protocol::InputEvent event;
            std::memcpy(&event, message.data(), message.size());
            if (event.magic != protocol::kInputMagic) return;
            seen->keyboard |= event.type == protocol::InputType::Keyboard && event.value1 == 0x1e;
            seen->control_key_request |= event.type == protocol::InputType::RequestKeyFrame;
            if (event.type == protocol::InputType::MouseMove) seen->last_input = event.sequence;
        }
    };
    host_callbacks.on_video_keyframe_requested = [seen] { seen->pli = true; };
    host_callbacks.on_video_feedback = [seen](WebRtcTransport::VideoFeedback feedback) {
        if (feedback.receiver_report) seen->receiver_report = true;
        if (feedback.delivered_bps) ++seen->delivery_reports;
    };
    host_callbacks.on_closed = [seen] { seen->remote_closed = true; };
    auto host_future = std::async(std::launch::async, accept_host, std::move(host_callbacks));

    WebRtcTransport::Callbacks client_callbacks;
    client_callbacks.on_video_open = [] {}; // A track opening is not a frame.
    client_callbacks.on_video_data_open = [] {}; // Also sufficient to opt into the extra channel.
    client_callbacks.on_video_binary = [seen](auto message) {
        std::lock_guard lock(seen->mutex);
        if (auto frame = seen->assembler.consume(message).frame) {
            ++seen->data_frames;
            seen->key = frame->key_frame;
            seen->frame = std::move(frame->payload);
        }
    };
    client_callbacks.on_video_frame = [seen](auto frame, std::uint64_t, bool key) {
        std::lock_guard lock(seen->mutex);
        ++seen->rtp_frames;
        seen->key = key;
        seen->frame = std::move(frame);
    };
    client_callbacks.on_audio_frame = [seen](auto packet, std::uint32_t) {
        std::lock_guard lock(seen->mutex);
        seen->audio = std::move(packet);
    };
    auto client = remoe::connect_client_transport(options, std::move(client_callbacks));
    auto host = host_future.get();
    wait_for([&] { return host->is_video_open() && client->is_video_open() && host->is_audio_open() &&
        (weak || (client->is_video_data_open() && host->is_video_data_open())); }, "Expected media tracks did not open");
    require(client->is_open() && host->is_open(), "Control channel not open");
    require(!weak || (!client->is_video_data_open() && !host->is_video_data_open()), "RTP opened a video DataChannel");
    if (weak) {
        wait_for([&] { return host->has_video_repair() && client->has_video_repair(); },
                 "Repair channel not negotiated");
        require(host->configure_video_pacing(40'000'000), "Pacer setup failed");
    } else {
        require(!client->has_video_repair() && !host->has_video_repair(), "Repair leaked into low latency");
    }

    const auto request = remoe::make_client_config(options);
    require(client->send_binary(bytes(request)), "Could not send ClientConfig");
    protocol::InputEvent event;
    event.type = protocol::InputType::Keyboard;
    event.value1 = 0x1e;
    require(client->send_binary(bytes(event)), "Could not send input");
    wait_for([&] { std::lock_guard lock(seen->mutex); return seen->got_config && seen->keyboard; },
             "Host did not receive control traffic");
    {
        std::lock_guard lock(seen->mutex);
        require(seen->config.flags == request.flags && seen->config.bitrate_bps == request.bitrate_bps,
                "Request changed in transit");
        require(seen->rtp_frames == 0 && seen->data_frames == 0, "Opening a channel counts as receiving video");
    }

    // A syntactically framed AV1 transport fixture, not a decodable/rasterized image.
    std::vector<std::uint8_t> frame{0x12, 0x00, 0x0a, 0x01, 0xaa, 0x32, 0x01, 0x44};
    auto send_frame = [&](std::uint64_t index) {
        if (weak) return host->send_video_frame(frame, 100'000 + index * 16'667);
        protocol::VideoChunkHeader chunk;
        chunk.flags = protocol::kFrameKey;
        chunk.frame_number = index;
        chunk.frame_size = static_cast<std::uint32_t>(frame.size());
        std::vector<std::uint8_t> packet(sizeof(chunk) + frame.size());
        std::memcpy(packet.data(), &chunk, sizeof(chunk));
        std::memcpy(packet.data() + sizeof(chunk), frame.data(), frame.size());
        return host->send_video_binary(packet);
    };
    require(send_frame(0), "Could not send initial frame");
    require(host->audio_bitrate_bps() == options.audio_bitrate_kbps * 1000, "Opus bitrate not honored");
    remoe::OpusAudioEncoder encoder(host->audio_bitrate_bps());
    const auto opus = encoder.encode(std::vector<float>(1920, 0.02f));
    require(host->send_audio_frame(opus, 100'000), "Could not send independent Opus");
    wait_for([&] { std::lock_guard lock(seen->mutex); return seen->frame == frame && seen->key; },
             "Client did not receive initial video key frame");
    wait_for([&] { std::lock_guard lock(seen->mutex); return seen->audio == opus; },
             "Client did not receive initial Opus packet");

    event.type = protocol::InputType::RequestKeyFrame;
    require(client->send_binary(bytes(event)), "Could not request recovery on control channel");
    if (weak) require(client->request_video_keyframe(), "Could not request RTP key frame");
    wait_for([&] { std::lock_guard lock(seen->mutex); return seen->control_key_request && (!weak || seen->pli); },
             "Recovery request did not reach Host");
    ++frame.back();
    if (weak) {
        // 16 KiB OBU spanning an entire protection group. PLI arms recovery
        // protection even on a lossless loopback connection.
        frame = {0x12, 0x00, 0x0a, 0x01, 0xaa, 0x32, 0x80, 0x80, 0x01};
        frame.resize(frame.size() + 16384, 0x45);
    }
    require(send_frame(1), "Could not send recovery frame in the same session");
    wait_for([&] { std::lock_guard lock(seen->mutex); return seen->frame == frame && seen->key; },
             "Client did not receive recovery frame");
    if (weak) wait_for([&] { return seen->receiver_report.load(); }, "RTCP report did not reach Host");
    {
        std::lock_guard lock(seen->mutex);
        require(seen->rtp_frames == (weak ? 2 : 0) && seen->data_frames == (weak ? 0 : 2), "Wrong actual receive path");
    }
    if (weak) {
        // Keep both directions busy across several feedback intervals. The
        // fixture consumes protocol packets only, never injects system input.
        std::atomic_bool send_failed = false;
        remoe::ClientInputSender input([&](const protocol::InputEvent& move) {
            if (client->send_binary(bytes(move))) return true;
            send_failed = true;
            return false;
        });
        protocol::InputEvent move;
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 2; i < frame_count + 2; ++i) {
            require(send_frame(i), "Paced frame failed");
            for (unsigned j = 0; j < 16; ++j) {
                ++move.sequence;
                move.value1 = static_cast<int>(move.sequence);
                require(input.post(move), "Input producer stalled");
                std::this_thread::sleep_until(start + move.sequence * 1ms);
            }
        }
        input.stop(true);
        wait_for([&] { return !send_failed && seen->last_input == move.sequence &&
            seen->delivery_reports >= frame_count / 32; }, "Concurrent input or feedback stalled");
        {
            std::lock_guard lock(seen->mutex);
            require(seen->rtp_frames > static_cast<int>(frame_count / 2), "Video stalled during concurrent input");
            std::cout << "Concurrent RTP frames=" << seen->rtp_frames << " feedback="
                      << seen->delivery_reports.load() << " last input=" << seen->last_input.load() << '\n';
        }
        wait_for([&] { return host->statistics().parity_sent && client->statistics().parity_received; },
                 "Protected RTP session did not carry parity");
    }
    client->close();
    if (!options.direct_host.empty()) wait_for([&] { return seen->remote_closed.load(); }, "Host did not observe direct close");
    host->close();
    require(!client->is_open() && !host->is_open(), "Transport did not close");
}
} // namespace

int main(int argc, char** argv) {
    try {
        const unsigned frame_count = argc == 2 && std::string_view(argv[1]) == "--stress" ? 2000 : 100;
        test_modes();
        test_host_rate();
        constexpr std::array<std::uint8_t, 12> sps{0, 0, 1, 0x68, 0x12, 0, 0, 0, 1, 0x67, 0x42, 0xe0};
        require(remoe::h264_profile_level_id(sps) == 0, "Truncated SPS was accepted");
        constexpr std::array<std::uint8_t, 8> valid_sps{0, 0, 0, 1, 0x67, 0x42, 0xe0, 0x1f};
        const auto profile = remoe::h264_profile_level_id(valid_sps);
        require(profile == 0x42e01f && remoe::h264_constrained_baseline(profile) &&
                !remoe::h264_constrained_baseline(0x64001f), "Unexpected H.264 SDP profile detection");
        if (argc == 2 && std::string_view(argv[1]) == "--options-only") {
            std::cout << "Client codec, mode, clipboard, profile and Host rate options passed\n";
            return 0;
        }
        // WebSocket bootstrap derives STUN from the signal host on UDP 3478.
        juice_server_config_t stun_config{};
        stun_config.bind_address = "127.0.0.1";
        stun_config.port = 3478;
        std::unique_ptr<juice_server_t, decltype(&juice_server_destroy)> stun(
            juice_server_create(&stun_config), juice_server_destroy);
        require(stun != nullptr, "Could not bind the loopback STUN fixture (UDP 3478)");
        // Use a test-only range below the usual Windows ephemeral ports. If
        // another local process owns a port, leave it alone and try the next.
        std::uint16_t port = 0;
        std::optional<remoe::DirectHostListener> listener;
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            port = static_cast<std::uint16_t>(20'000 + (GetCurrentProcessId() + attempt) % 20'000);
            try {
                listener.emplace("127.0.0.1", port);
                break;
            } catch (const std::runtime_error& e) {
                if (attempt == 7 || !std::string_view(e.what()).starts_with("bind/listen failed")) throw;
            }
        }
        for (const auto mode : {ClientVideoMode::WeakNetwork, ClientVideoMode::LowLatency}) {
            remoe::ClientOptions options;
            options.video_mode = mode;
            options.direct_host = "127.0.0.1";
            options.direct_key.assign(64, 'a'); // Disposable fixture only.
            options.direct_port = port;
            options.audio_bitrate_kbps = 32;
            std::cout << remoe::client_video_mode_name(mode) << " direct\n" << std::flush;
            const auto deadline = std::chrono::steady_clock::now() + 10s;
            test_transport(options, frame_count, [&](auto callbacks) {
                return listener->accept(options.direct_key, std::move(callbacks), [&] {
                    return std::chrono::steady_clock::now() >= deadline;
                });
            });

            std::cout << remoe::client_video_mode_name(mode) << " signaling\n" << std::flush;
            LoopbackSignaling signaling;
            options.direct_host.clear();
            options.signaling_url = remoe::create_webrtc_signaling_invite(signaling.url());
            test_transport(options, frame_count, [&](auto callbacks) {
                return remoe::establish_webrtc_over_websocket(WebRtcTransport::Role::Answerer,
                    options.signaling_url, std::move(callbacks), 10s, {}, {}, WebRtcTransport::VideoCodec::AV1);
            });
        }
        std::cout << "Client mode, flags, CBR conflict and Host rate telemetry passed; "
                     "direct and signaling loopback: AV1 receive route, Opus, input, key frames, and close passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
