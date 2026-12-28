#include "webrtc_transport.h"
#include "stream_status.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

enum class EventKind {
    Description,
    Candidate,
};

struct SignalingEvent {
    EventKind kind;
    bool from_offerer;
    std::string value;
    std::string metadata;
};

struct SharedState {
    bool legacy_sdp = false;
    bool mobile_control_offer = false;
    bool combined_offer = false;
    std::optional<remoe::VideoCodec> expected_answer_codec;
    std::string_view hevc_fmtp_override;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<SignalingEvent> signaling_events;
    bool offerer_open = false;
    bool answerer_open = false;
    bool offerer_video_open = false;
    bool answerer_video_open = false;
    bool offerer_video_data_open = false;
    bool answerer_video_data_open = false;
    std::string answerer_text;
    std::vector<std::uint8_t> offerer_binary;
    std::vector<std::uint8_t> offerer_video_frame;
    bool offerer_video_key_frame = false;
    std::vector<std::uint8_t> offerer_video_binary;
    bool answerer_keyframe_requested = false;
    std::vector<std::string> errors;
};

remoe::WebRtcTransport::Callbacks callbacks_for(SharedState& state, bool offerer) {
    remoe::WebRtcTransport::Callbacks callbacks;
    callbacks.on_local_description = [&state, offerer](auto description) {
        {
            std::lock_guard lock(state.mutex);
            state.signaling_events.push_back(
                {EventKind::Description, offerer, std::move(description.sdp),
                    std::move(description.type)});
        }
        state.changed.notify_all();
    };
    callbacks.on_local_candidate = [&state, offerer](auto candidate) {
        {
            std::lock_guard lock(state.mutex);
            state.signaling_events.push_back(
                {EventKind::Candidate, offerer, std::move(candidate.candidate),
                    std::move(candidate.mid)});
        }
        state.changed.notify_all();
    };
    callbacks.on_open = [&state, offerer] {
        {
            std::lock_guard lock(state.mutex);
            (offerer ? state.offerer_open : state.answerer_open) = true;
        }
        state.changed.notify_all();
    };
    callbacks.on_video_open = [&state, offerer] {
        {
            std::lock_guard lock(state.mutex);
            (offerer ? state.offerer_video_open : state.answerer_video_open) = true;
        }
        state.changed.notify_all();
    };
    callbacks.on_video_data_open = [&state, offerer] {
        {
            std::lock_guard lock(state.mutex);
            (offerer ? state.offerer_video_data_open : state.answerer_video_data_open) = true;
        }
        state.changed.notify_all();
    };
    callbacks.on_text = [&state, offerer](std::string message) {
        if (offerer) return;
        {
            std::lock_guard lock(state.mutex);
            state.answerer_text = std::move(message);
        }
        state.changed.notify_all();
    };
    callbacks.on_binary = [&state, offerer](std::vector<std::uint8_t> message) {
        if (!offerer) return;
        {
            std::lock_guard lock(state.mutex);
            state.offerer_binary = std::move(message);
        }
        state.changed.notify_all();
    };
    callbacks.on_video_binary = [&state, offerer](std::vector<std::uint8_t> message) {
        if (!offerer) return;
        {
            std::lock_guard lock(state.mutex);
            state.offerer_video_binary = std::move(message);
        }
        state.changed.notify_all();
    };
    callbacks.on_video_frame = [&state, offerer](std::vector<std::uint8_t> message,
                                                  std::uint64_t, bool key_frame) {
        if (!offerer) return;
        {
            std::lock_guard lock(state.mutex);
            state.offerer_video_frame = std::move(message);
            state.offerer_video_key_frame = key_frame;
        }
        state.changed.notify_all();
    };
    callbacks.on_video_keyframe_requested = [&state, offerer] {
        if (offerer) return;
        {
            std::lock_guard lock(state.mutex);
            state.answerer_keyframe_requested = true;
        }
        state.changed.notify_all();
    };
    callbacks.on_error = [&state, offerer](std::string error) {
        {
            std::lock_guard lock(state.mutex);
            state.errors.push_back(std::string(offerer ? "offerer: " : "answerer: ") + error);
        }
        state.changed.notify_all();
    };
    return callbacks;
}

bool pump_until(SharedState& state, remoe::WebRtcTransport& offerer,
    remoe::WebRtcTransport& answerer, std::chrono::steady_clock::time_point deadline,
    const auto& complete) {
    while (std::chrono::steady_clock::now() < deadline) {
        SignalingEvent event{};
        bool has_event = false;
        {
            std::unique_lock lock(state.mutex);
            if (complete()) return true;
            state.changed.wait_for(lock, 50ms,
                [&] { return !state.signaling_events.empty() || complete(); });
            if (complete()) return true;
            if (!state.signaling_events.empty()) {
                event = std::move(state.signaling_events.front());
                state.signaling_events.pop_front();
                has_event = true;
            }
        }

        if (!has_event) continue;
        auto& destination = event.from_offerer ? answerer : offerer;
        if (event.kind == EventKind::Description) {
            if (event.from_offerer && !state.hevc_fmtp_override.empty()) {
                const auto pos = event.value.find("profile-id=1");
                if (pos == std::string::npos) throw std::runtime_error("Test offer did not contain its H.265 profile");
                event.value.replace(pos, std::string_view("profile-id=1").size(), state.hevc_fmtp_override);
            }
            if (!event.from_offerer && state.expected_answer_codec) {
                for (const auto codec : {remoe::VideoCodec::H265, remoe::VideoCodec::H264, remoe::VideoCodec::AV1}) {
                    const auto rtpmap = " " + std::string(remoe::video_codec_name(codec)) + "/90000";
                    if ((event.value.find(rtpmap) != std::string::npos) != (codec == *state.expected_answer_codec))
                        throw std::runtime_error("Answer did not retain exactly the expected video codec");
                }
            }
            if (state.legacy_sdp) {
                const auto pos = event.value.find("a=x-remoe-repair:1");
                if (pos != std::string::npos)
                    event.value.erase(pos, event.value.find('\n', pos) + 1 - pos);
                const auto status = event.value.find("a=x-remoe-stream-status:12");
                if (status != std::string::npos) {
                    if (!event.from_offerer) throw std::runtime_error("Unexpected v12 echo to a legacy client");
                    event.value.erase(status, event.value.find('\n', status) + 1 - status);
                }
            }
            // The native receiver does not request these Android-only extensions.
            // Insert a mobile offer into the real signaling exchange; the response
            // must confirm only the unambiguous intersection with host handlers.
            if (state.combined_offer && event.from_offerer) {
                std::string controls;
                for (const auto& ext : remoe::kControlExtensions) {
                    controls += "a=" + std::string(ext.attribute) + "\r\n";
                }
                event.value.insert(event.value.find("m="), controls);
            } else if (state.mobile_control_offer && event.from_offerer) {
                const auto media = event.value.find("m=");
                event.value.insert(media, "a=x-remoe-text-edits:1\r\n"
                                          "a=x-remoe-displays:1\r\n"
                                          "a=x-remoe-displays:2\r\n"
                                          "a=x-remoe-clipboard-history:1\r\n");
            } else if (!event.from_offerer) {
                const auto session = event.value.substr(0, event.value.find("m="));
                for (const auto& ext : remoe::kControlExtensions) {
                    const bool requested = state.combined_offer ||
                        (state.mobile_control_offer && ext.flag == remoe::SessionExtension::TextEdits);
                    const bool echoed = session.find("a=" + std::string(ext.attribute) + "\r\n") != std::string::npos;
                    if (echoed != requested) throw std::runtime_error("unexpected control extension in answer");
                }
            }
            destination.set_remote_description(event.value, event.metadata);
        } else {
            destination.add_remote_candidate(event.value, event.metadata);
        }
    }
    return false;
}

void check_stream_status(SharedState& state, remoe::WebRtcTransport& offerer,
                         remoe::WebRtcTransport& answerer, bool upgraded) {
    if (offerer.has_stream_status_v12() != upgraded || answerer.has_stream_status_v12() != upgraded)
        throw std::runtime_error("Unexpected per-session stream status capability");
    // Actual control-channel serialization from the same method the Host uses.
    std::vector<std::uint8_t> expected = {
        0x52, 0x4d, 0x53, 0x54, 12, 0, 20, 0, 4, 3, 2, 1,
        8, 7, 6, 5, 4, 3, 2, 1,
    };
    if (upgraded) {
        expected[6] = 24;
        expected.insert(expected.end(), {0xd2, 0x04, 0, 0});
    }
    if (!answerer.send_stream_status(0x01020304, 0x0102030405060708ULL, 1234) ||
        !pump_until(state, offerer, answerer, std::chrono::steady_clock::now() + 5s, [&] {
            return state.offerer_binary == expected;
        })) throw std::runtime_error("Wrong stream status bytes on the control channel");

    // Keep this packet in sync with the Android CursorStateCodec fixture.
    remoe::protocol::CursorState cursor;
    cursor.flags = remoe::protocol::kCursorVisible | remoe::protocol::kCursorInsideOutput;
    cursor.x = 65535;
    cursor.sequence = 0xffffffffu;
    const std::vector<std::uint8_t> cursor_bytes = {
        0x43, 0x55, 0x52, 0x53, 12, 0, 24, 0, 5, 0, 0, 0,
        0xff, 0xff, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff,
    };
    if (!answerer.send_binary({reinterpret_cast<const std::uint8_t*>(&cursor), sizeof(cursor)}) ||
        !pump_until(state, offerer, answerer, std::chrono::steady_clock::now() + 5s, [&] {
            return state.offerer_binary == cursor_bytes;
        })) throw std::runtime_error("Wrong V12 cursor report on the control channel");

    const auto decoded = remoe::protocol::decode_stream_status(expected, upgraded);
    if (!decoded || decoded->rate.media_bitrate_bps != 0x01020304 ||
        decoded->rate.pacing_bitrate_bps != 0x0102030405060708ULL ||
        decoded->encode_time_us != (upgraded ? 1234u : 0u))
        throw std::runtime_error("Failed to decode delivered stream status");
    if (upgraded) {
        if (remoe::protocol::decode_stream_status(expected, false))
            throw std::runtime_error("Accepted unnegotiated v12 stream status");
        expected[4] = 11;
        if (remoe::protocol::decode_stream_status(expected, true))
            throw std::runtime_error("Accepted a different control protocol version");
        expected[4] = 12;
        expected[6] = 20;
        if (remoe::protocol::decode_stream_status(expected, true))
            throw std::runtime_error("Accepted mismatched stream status size");
    }
}

void check_native_codecs(std::vector<remoe::VideoCodec> offered,
                         std::optional<std::vector<remoe::VideoCodec>> available,
                         remoe::VideoCodec legacy, std::optional<remoe::VideoCodec> expected,
                         const std::vector<std::uint8_t>& frame = {}, std::string_view hevc_fmtp_override = {},
                         bool combined_offer = false) {
    using Transport = remoe::WebRtcTransport;
    SharedState state;
    state.expected_answer_codec = expected;
    state.hevc_fmtp_override = hevc_fmtp_override;
    Transport::Configuration host;
    host.bind_address = "127.0.0.1";
    host.video_direction = Transport::VideoDirection::SendOnly;
    host.video_codec = legacy;
    host.video_codecs = std::move(available);
    state.combined_offer = combined_offer;
    auto handlers = callbacks_for(state, false);
    for (const auto& ext : remoe::kControlExtensions) handlers.control_extensions.push_back(ext.flag);
    Transport answerer(host, std::move(handlers));

    Transport::Configuration client;
    client.bind_address = "127.0.0.1";
    client.role = Transport::Role::Offerer;
    client.video_direction = Transport::VideoDirection::ReceiveOnly;
    client.video_codec = remoe::VideoCodec::AV1;
    if (!offered.empty()) client.video_codecs = std::move(offered);
    Transport offerer(client, callbacks_for(state, true));
    answerer.start();
    offerer.start();

    bool connected = false;
    try {
        connected = pump_until(state, offerer, answerer, std::chrono::steady_clock::now() + 5s, [&] {
            return state.offerer_open && state.answerer_open && state.offerer_video_open && state.answerer_video_open;
        });
    } catch (const std::invalid_argument& error) {
        if (!expected && std::string_view(error.what()) == "No compatible native RTP video codec") return;
        throw;
    }
    if (!expected || !connected || offerer.negotiated_video_codec() != *expected ||
        answerer.negotiated_video_codec() != *expected) {
        throw std::runtime_error("Native RTP codec negotiation failed");
    }
    for (const auto& ext : remoe::kControlExtensions) {
        if (answerer.supports_extension(ext.flag) != combined_offer)
            throw std::runtime_error("control extension mismatch with negotiated video");
    }
    if (combined_offer && !answerer.has_stream_status_v12())
        throw std::runtime_error("control extensions replaced stream telemetry");
    if (!frame.empty() && (!answerer.send_video_frame(frame, 123'000) ||
        !pump_until(state, offerer, answerer, std::chrono::steady_clock::now() + 5s, [&] {
            return state.offerer_video_frame == frame && state.offerer_video_key_frame;
        }))) throw std::runtime_error("Native RTP access unit or key frame classification changed");
}

} // namespace

int main() {
    try {
        bool turn_rejected = false;
        try {
            remoe::WebRtcTransport::Configuration forbidden_config;
            forbidden_config.ice_servers = {"turn:example.invalid:3478"};
            remoe::WebRtcTransport forbidden_transport(forbidden_config, {});
        } catch (const std::invalid_argument&) {
            turn_rejected = true;
        }
        if (!turn_rejected) {
            throw std::runtime_error("WebRTC transport accepted a TURN server");
        }

        SharedState state;

        remoe::WebRtcTransport::Configuration answerer_config;
        answerer_config.bind_address = "127.0.0.1";
        answerer_config.role = remoe::WebRtcTransport::Role::Answerer;
        answerer_config.video_direction = remoe::WebRtcTransport::VideoDirection::SendOnly;
        answerer_config.video_codec = remoe::WebRtcTransport::VideoCodec::H264;
        answerer_config.enable_video_data_channel = true;
        using Extension = remoe::SessionExtension;
        state.mobile_control_offer = true;
        auto handlers = callbacks_for(state, false);
        handlers.control_extensions = {Extension::TextEdits, Extension::Displays};
        remoe::WebRtcTransport answerer(answerer_config, std::move(handlers));
        if (answerer.supports_extension(Extension::TextEdits)) return 1;

        remoe::WebRtcTransport::Configuration offerer_config;
        offerer_config.bind_address = "127.0.0.1";
        offerer_config.role = remoe::WebRtcTransport::Role::Offerer;
        offerer_config.video_direction = remoe::WebRtcTransport::VideoDirection::ReceiveOnly;
        offerer_config.video_codec = remoe::WebRtcTransport::VideoCodec::H264;
        offerer_config.enable_video_data_channel = true;
        remoe::WebRtcTransport offerer(offerer_config, callbacks_for(state, true));

        answerer.start();
        offerer.start();

        const auto open_deadline = std::chrono::steady_clock::now() + 15s;
        const bool connected = pump_until(state, offerer, answerer, open_deadline, [&] {
            return state.offerer_open && state.answerer_open &&
                state.offerer_video_open && state.answerer_video_open &&
                state.offerer_video_data_open && state.answerer_video_data_open;
        });
        if (!connected) {
            std::cerr << "Timed out opening the host-candidate DataChannel\n";
            return 1;
        }
        if (!answerer.configure_video_pacing(10'000'000) ||
            answerer.configure_video_pacing(10'000'000)) {
            std::cerr << "WebRTC sender rejected one-time RTP pacing setup\n";
            return 1;
        }
        if (!answerer.update_video_pacing(12'000'000, std::chrono::milliseconds(3))) {
            std::cerr << "WebRTC sender rejected runtime RTP pacing update\n";
            return 1;
        }
        const auto pacing = answerer.video_pacing_statistics();
        if (pacing.pacing_bitrate_bps != 12'000'000 ||
            pacing.pacing_interval != std::chrono::milliseconds(3)) {
            std::cerr << "WebRTC sender did not publish updated pacing state\n";
            return 1;
        }

        constexpr std::string_view text = "remoe-webrtc-smoke";
        const std::array<std::uint8_t, 4> binary = {0x52, 0x4d, 0x4f, 0x45};
        const std::array<std::uint8_t, 3> video_binary = {0x56, 0x43, 0x48};
        const std::vector<std::uint8_t> video = {
            0x00, 0x00, 0x00, 0x01, 0x65, 0x52, 0x4d, 0x4f, 0x45};
        if (!offerer.send_text(text) || !answerer.send_binary(binary) ||
            !answerer.send_video_binary(video_binary) ||
            !answerer.send_video_frame(video, 123'456)) {
            std::cerr << "WebRTC transport rejected an outbound message\n";
            return 1;
        }

        const auto message_deadline = std::chrono::steady_clock::now() + 5s;
        const bool delivered = pump_until(state, offerer, answerer, message_deadline, [&] {
            return state.answerer_text == text && state.offerer_binary ==
                std::vector<std::uint8_t>(binary.begin(), binary.end()) &&
                state.offerer_video_binary ==
                    std::vector<std::uint8_t>(video_binary.begin(), video_binary.end()) &&
                state.offerer_video_frame == video;
        });
        if (!delivered) {
            std::cerr << "Timed out delivering DataChannel messages\n";
            return 1;
        }
        check_stream_status(state, offerer, answerer, true);
        if (!answerer.supports_extension(Extension::TextEdits) ||
            answerer.supports_extension(Extension::Displays) ||
            answerer.supports_extension(Extension::ClipboardHistory)) return 1;

        // Fixed-quality screen content can produce an access unit larger than
        // the pacer's nominal byte budget. It must be admitted as one complete
        // frame rather than rejected as queue overflow.
        std::vector<std::uint8_t> large_video(1024 * 1024, 0x52);
        large_video[0] = 0x00;
        large_video[1] = 0x00;
        large_video[2] = 0x00;
        large_video[3] = 0x01;
        large_video[4] = 0x65;
        if (!answerer.send_video_frame(large_video, 223'456)) {
            std::cerr << "WebRTC transport rejected a large fixed-quality frame\n";
            return 1;
        }
        const bool large_delivered = pump_until(
            state, offerer, answerer, std::chrono::steady_clock::now() + 5s, [&] {
                return state.offerer_video_frame == large_video;
            });
        if (!large_delivered) {
            std::cerr << "Timed out delivering a large fixed-quality frame\n";
            return 1;
        }

        if (!offerer.request_video_keyframe()) {
            std::cerr << "Receive track rejected an RTCP PLI request\n";
            return 1;
        }
        const bool pli_delivered = pump_until(state, offerer, answerer,
            std::chrono::steady_clock::now() + 5s, [&] {
                return state.answerer_keyframe_requested;
            });
        if (!pli_delivered) {
            std::cerr << "Timed out delivering RTCP PLI feedback\n";
            return 1;
        }

        {
            std::lock_guard lock(state.mutex);
            if (!state.errors.empty()) {
                for (const auto& error : state.errors) std::cerr << error << '\n';
                return 1;
            }
        }

        const auto stats = offerer.statistics();
        if (!stats.local_candidate || !stats.remote_candidate) {
            std::cerr << "Connected DataChannel has no selected ICE candidate pair\n";
            return 1;
        }

        // Exercise Remoe's AOMedia AV1 RTP depacketizer too. libdatachannel provides
        // AV1 packetization but does not ship an AV1 depacketizer in 0.24.x.
        SharedState av1_state;
        remoe::WebRtcTransport::Configuration av1_answerer_config;
        av1_answerer_config.bind_address = "127.0.0.1";
        av1_answerer_config.role = remoe::WebRtcTransport::Role::Answerer;
        av1_answerer_config.video_direction =
            remoe::WebRtcTransport::VideoDirection::SendOnly;
        av1_answerer_config.video_codec = remoe::WebRtcTransport::VideoCodec::AV1;
        av1_state.legacy_sdp = true;
        auto legacy_handlers = callbacks_for(av1_state, false);
        legacy_handlers.control_extensions = {Extension::TextEdits, Extension::ClipboardHistory, Extension::Displays};
        remoe::WebRtcTransport av1_answerer(av1_answerer_config, std::move(legacy_handlers));
        remoe::WebRtcTransport::Configuration av1_offerer_config;
        av1_offerer_config.bind_address = "127.0.0.1";
        av1_offerer_config.role = remoe::WebRtcTransport::Role::Offerer;
        av1_offerer_config.video_direction =
            remoe::WebRtcTransport::VideoDirection::ReceiveOnly;
        av1_offerer_config.video_codec = remoe::WebRtcTransport::VideoCodec::AV1;
        remoe::WebRtcTransport av1_offerer(
            av1_offerer_config, callbacks_for(av1_state, true));
        av1_answerer.start();
        av1_offerer.start();
        if (!pump_until(av1_state, av1_offerer, av1_answerer,
                std::chrono::steady_clock::now() + 15s, [&] {
                    return av1_state.offerer_open && av1_state.answerer_open &&
                        av1_state.offerer_video_open && av1_state.answerer_video_open;
                })) {
            std::cerr << "Timed out opening the AV1 video track\n";
            return 1;
        }
        if (av1_answerer.has_video_repair() || av1_offerer.has_video_repair()) return 1;
        check_stream_status(av1_state, av1_offerer, av1_answerer, false);
        for (const auto& extension : remoe::kControlExtensions) {
            if (av1_answerer.supports_extension(extension.flag)) return 1;
        }
        if (!av1_answerer.configure_video_pacing(10'000'000)) {
            std::cerr << "AV1 sender rejected RTP pacing setup\n";
            return 1;
        }
        // A Temporal Delimiter, Sequence Header, Metadata OBU and a fragmented
        // Frame OBU. The separate Metadata and Frame OBUs both start with Z=0
        // in the AV1 RTP payload format; only the first starts the temporal unit.
        // The payload format strips the delimiter on send; Remoe restores it for the
        // native oneVPL low-overhead AV1 decoder. The large OBU also exercises
        // Z/Y continuation across multiple RTP packets.
        std::vector<std::uint8_t> av1_frame = {
            0x12, 0x00, 0x0a, 0x01, 0xaa,
            0x2a, 0x02, 0xde, 0xad,
            0x32, 0x80, 0x20};
        for (std::size_t index = 0; index < 4096; ++index) {
            av1_frame.push_back(static_cast<std::uint8_t>(index));
        }
        if (!av1_answerer.send_video_frame(av1_frame, 654'321) ||
            !pump_until(av1_state, av1_offerer, av1_answerer,
                std::chrono::steady_clock::now() + 5s, [&] {
                    return av1_state.offerer_video_frame == av1_frame;
                })) {
            std::cerr << "AV1 frame changed during RTP packetization/depacketization\n";
            return 1;
        }

        using Codec = remoe::VideoCodec;
        // Use synthetic NAL units, not a sample recording. The IDR requires fragmentation.
        std::vector<std::uint8_t> hevc = {0, 0, 0, 1, 0x40, 1, 0x34, 0, 0, 0, 1, 0x26, 1};
        hevc.resize(4200, 0xcd);
        check_native_codecs({Codec::H265, Codec::AV1, Codec::H264},
                            std::vector{Codec::AV1, Codec::H265, Codec::H264}, Codec::AV1, Codec::H265, hevc, {}, true);
        check_native_codecs({Codec::H265, Codec::H264, Codec::AV1}, {}, Codec::H264,
                            Codec::H264, {0, 0, 0, 1, 0x65, 0x55, 0x33});
        check_native_codecs({Codec::H265, Codec::AV1, Codec::H264}, {}, Codec::AV1, Codec::AV1, av1_frame);
        check_native_codecs({}, std::vector{Codec::H265, Codec::AV1}, Codec::AV1, Codec::AV1, av1_frame);
        check_native_codecs({Codec::H265}, std::vector{Codec::H264}, Codec::H264, std::nullopt);
        check_native_codecs({Codec::AV1}, std::vector<Codec>{}, Codec::AV1, std::nullopt);
        check_native_codecs({Codec::H265, Codec::AV1}, std::vector{Codec::H265, Codec::AV1},
                            Codec::AV1, Codec::AV1, av1_frame, "profile-id=2");
        check_native_codecs({Codec::H265}, std::vector{Codec::H265}, Codec::AV1, std::nullopt, {},
                            "profile-id=1;sprop-max-don-diff=1");
        check_native_codecs({Codec::H265}, std::vector{Codec::H265}, Codec::AV1, std::nullopt, {},
                            "profile-id=1;tx-mode=MRST");

        std::cout << "WebRTC transport smoke test passed (including native codec negotiation)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WebRTC transport smoke test failed: " << error.what() << '\n';
        return 1;
    }
}
