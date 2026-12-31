// Native offerer and paired answerer over real loopback WebRTC; no devices or file I/O.
#include "paired_client_wire.h"
#include "clipboard.h"
#include "file_clipboard.h"
#include "webrtc_transport.h"
#if REMOE_ENABLE_SYSTEM_AUDIO
#include "opus_audio.h"
#endif

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
namespace protocol = remoe::protocol;
namespace native = remoe::paired_client_wire;
namespace wire = remoe::paired_wire;
using Transport = remoe::WebRtcTransport;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kClient = 0, kHost = 1;

struct Signal {
    std::size_t from;
    bool description;
    std::string body;
    std::string metadata;
};

struct Exchange {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Signal> signals;
    std::array<std::deque<Bytes>, 2> received;
    std::string error;
    native::ClientControl control;
    bool answer_accepted = false;
    native::Answer capabilities;
#if REMOE_ENABLE_SYSTEM_AUDIO
    std::deque<Bytes> audio;
#endif

    void publish(auto change) {
        const std::lock_guard lock(mutex);
        change();
        changed.notify_one();
    }
};

struct Scenario {
    const char* name;
    bool paired_host;
    bool advertise_files;
    bool request_extensions;
    bool allow_audio;
    std::uint16_t version;
    std::uint32_t extensions;
};

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Bytes bytes_of(const auto& message) {
    const auto* start = reinterpret_cast<const std::uint8_t*>(&message);
    return Bytes(start, start + sizeof(message));
}

Bytes file_cancel(std::uint8_t id) {
    remoe::FileClipboardHeader cancel;
    cancel.kind = 4;
    cancel.id = id;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&cancel);
    return Bytes(bytes, bytes + sizeof(cancel));
}

Transport::Callbacks callbacks(const std::shared_ptr<Exchange>& state, std::size_t side) {
    Transport::Callbacks result;
    result.on_local_description = [state, side](Transport::LocalDescription desc) {
        state->publish([&] {
            state->signals.push_back({side, true, std::move(desc.sdp), std::move(desc.type)});
        });
    };
    result.on_local_candidate = [state, side](Transport::IceCandidate candidate) {
        state->publish([&] {
            state->signals.push_back({side, false, std::move(candidate.candidate), std::move(candidate.mid)});
        });
    };
    result.on_open = [state] { state->publish([] {}); };
    result.on_video_open = result.on_open;
    result.on_binary = [state, side](Bytes payload) {
        state->publish([&] { state->received[side].push_back(std::move(payload)); });
    };
    result.on_error = [state, side](std::string message) {
        state->publish([&] {
            if (state->error.empty()) state->error = (side == kHost ? "host: " : "client: ") + message;
        });
    };
    return result;
}

void run(const Scenario& scenario) {
    const auto state = std::make_shared<Exchange>();
    Transport::Configuration host_config;
    host_config.role = Transport::Role::Answerer;
    host_config.video_direction = Transport::VideoDirection::SendOnly;
    host_config.bind_address = "127.0.0.1";
    host_config.paired_control = scenario.paired_host;
    host_config.paired_file = scenario.advertise_files;
    host_config.allow_system_audio_send = scenario.allow_audio;
    Transport host(host_config, callbacks(state, kHost));

    Transport::Configuration client_config;
    client_config.role = Transport::Role::Offerer;
    client_config.video_direction = Transport::VideoDirection::ReceiveOnly;
    client_config.bind_address = "127.0.0.1";
    auto client_callbacks = callbacks(state, kClient);
    client_callbacks.on_remote_answer = [state, request = scenario.request_extensions](std::string_view sdp) {
        const auto accepted = state->control.lock_answer("answer", sdp, request, request);
        state->publish([&] {
            if (!accepted) {
                state->error = "client: accepted Answer could not be locked exactly once";
                return;
            }
            state->capabilities = native::answer_capabilities("answer", sdp);
            state->answer_accepted = true;
        });
    };
#if REMOE_ENABLE_SYSTEM_AUDIO
    constexpr std::uint32_t kOpusBitrate = 96000;
    client_callbacks.receive_audio_bitrate_bps = kOpusBitrate;
    client_callbacks.on_audio_frame = [state](Bytes packet, std::uint32_t) {
        state->publish([&] { state->audio.push_back(std::move(packet)); });
    };
#endif
    Transport client(client_config, std::move(client_callbacks));

    const std::array<Transport*, 2> peers{&client, &host};
    std::array<bool, 2> described{};
    std::array<std::vector<Signal>, 2> deferred_ice;
    const auto relay = [&](Signal signal) {
        const auto recipient = signal.from == kHost ? kClient : kHost;
        auto& remote = *peers[recipient];
        if (signal.description) {
            remote.set_remote_description(signal.body, signal.metadata);
            described[recipient] = true;
            for (const auto& pending : deferred_ice[recipient])
                remote.add_remote_candidate(pending.body, pending.metadata);
            deferred_ice[recipient].clear();
        } else if (described[recipient]) {
            remote.add_remote_candidate(signal.body, signal.metadata);
        } else {
            deferred_ice[recipient].push_back(std::move(signal));
        }
    };
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    const auto pump = [&](auto done, const char* timeout) {
        std::unique_lock lock(state->mutex);
        for (;;) {
            if (!state->error.empty()) throw std::runtime_error(state->error);
            if (done()) return;
            if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(timeout);
            if (state->signals.empty()) {
                state->changed.wait_for(lock, 25ms);
                continue;
            }
            auto signal = std::move(state->signals.front());
            state->signals.pop_front();
            lock.unlock(); // Setting remote SDP can synchronously publish the accepted Answer.
            relay(std::move(signal));
            lock.lock();
        }
    };
    const auto next = [&](std::size_t side, const char* timeout) {
        pump([&] { return !state->received[side].empty(); }, timeout);
        const std::lock_guard lock(state->mutex);
        auto packet = std::move(state->received[side].front());
        state->received[side].pop_front();
        return packet;
    };

    host.start();
    client.start();
    pump([&] { return state->answer_accepted && client.is_open() && host.is_open() &&
                     client.is_video_open() && host.is_video_open(); },
         "accepted SDP, control or video track missing");
    const auto caps = state->capabilities;
    check(caps.paired == scenario.paired_host && caps.adaptation == scenario.paired_host &&
          caps.files == scenario.advertise_files, "wrong capabilities on accepted Answer");

    protocol::ClientConfig config;
    config.flags = protocol::kClientClipboardText | protocol::kClientStreamStatus |
                   protocol::kClientCursorState | protocol::kClientLowLatencyVideo;
    config.rate_control = protocol::VideoRateControl::Cbr;
    auto expected_config = config;
    expected_config.flags |= scenario.extensions;
    if (scenario.extensions & wire::kClientWeakNetwork) {
        expected_config.flags &= ~protocol::kClientLowLatencyVideo;
    }
    check(state->control.send_config(config), "native Config adapter rejected the first Config");
    const auto negotiated = state->control.negotiated();
    check(config.version == scenario.version && config.flags == expected_config.flags &&
          negotiated.version == config.version && negotiated.client_flags == config.flags,
          "wrong negotiated native Config version or flags");
    check(client.send_binary(bytes_of(config)), "native Config send failed");
    check(next(kHost, "Config missing at host") == bytes_of(expected_config), "wrong host Config bytes");
    if (scenario.paired_host) {
        check(host.paired_version() == scenario.version && host.paired_client_flags() == config.flags,
              "wrong host version or flags");
    } else {
        check(host.paired_version() == 0, "legacy host must not activate paired translation");
    }

    const auto translation = scenario.version == wire::kPairedVersion ? wire::Result::Rewrite : wire::Result::Pass;
    protocol::InputEvent input;
    input.type = protocol::InputType::MouseMoveRelative; // only compared as data; never injected
    input.value1 = -23;
    input.value2 = 61;
    input.sequence = 7;
    auto raw_input = bytes_of(input);
    check(state->control.send(raw_input) == translation && wire::read_u16(raw_input, 4) == scenario.version,
          "InputEvent outbound adapter used the wrong version");
    check(client.send_binary(raw_input), "InputEvent send failed");
    check(next(kHost, "InputEvent missing at host") == bytes_of(input), "InputEvent changed before delivery");

    protocol::StreamHeader stream;
    stream.width = 3440;
    stream.height = 1440;
    stream.fps_num = 60;
    stream.bitrate_bps = 20000000;
    check(host.send_binary(bytes_of(stream)), "StreamHeader send failed");
    auto raw_header = next(kClient, "StreamHeader missing at client");
    check(raw_header.size() == sizeof(stream) && wire::read_u16(raw_header, 4) == scenario.version,
          "StreamHeader had the wrong size or wire version");
    check(state->control.receive(raw_header) == translation && raw_header == bytes_of(stream),
          "StreamHeader changed after the inbound adapter");

    // Real control channels and production clipboard codec, no Windows clipboard access.
    const auto phone_text = remoe::make_clipboard_message("  中文\r\n🌱  ", 0xffffffffu);
    auto request = phone_text;
    check(state->control.send(request) == translation && wire::read_u16(request, 4) == scenario.version,
          "wrong client CLIP version");
    check(client.send_binary(request), "client CLIP send failed");
    const auto at_host = next(kHost, "CLIP missing at host");
    check(remoe::validate_clipboard_message(at_host) && at_host == phone_text, "host CLIP payload changed");
    const auto computer_text = remoe::make_clipboard_message("电脑\t→ 手机", 5);
    check(host.send_binary(computer_text), "host CLIP send failed");
    auto at_client = next(kClient, "CLIP missing at client");
    check(wire::read_u16(at_client, 4) == scenario.version && state->control.receive(at_client) == translation &&
          remoe::validate_clipboard_message(at_client) && at_client == computer_text, "client CLIP changed");

    auto from_client = file_cancel(1);
    if (scenario.extensions & wire::kClientFile) {
        check(state->control.send(from_client) == wire::Result::Pass && from_client == file_cancel(1),
              "native FCLP send must not rewrite bytes");
        check(client.send_binary(from_client), "client FCLP send failed");
        check(next(kHost, "FCLP missing at host") == from_client, "host FCLP bytes changed");
        check(host.send_binary(file_cancel(2)), "host FCLP send failed");
        auto from_host = next(kClient, "FCLP missing at client");
        check(state->control.receive(from_host) == wire::Result::Pass && from_host == file_cancel(2),
              "native FCLP receive must not rewrite bytes");
    } else {
        check(state->control.send(from_client) == wire::Result::Reject &&
              state->control.receive(from_client) == wire::Result::Reject, "native FCLP possible without negotiation");
        if (scenario.paired_host) check(!host.send_binary(file_cancel(2)), "host FCLP possible without negotiation");
    }

#if REMOE_ENABLE_SYSTEM_AUDIO
    std::array<float, remoe::kAudioChannels * remoe::kAudioFrameSamples> samples{};
    const auto opus = remoe::OpusAudioEncoder(kOpusBitrate).encode(samples);
    check(!opus.empty(), "could not encode a synthetic Opus frame");
    if (scenario.allow_audio) {
        pump([&] { return host.is_audio_open(); }, "authorized audio track never opened");
        check(host.audio_send_bitrate_bps() == kOpusBitrate && client.audio_receive_bitrate_bps() == kOpusBitrate,
              "authorized Opus bitrate not negotiated on both peers");
        check(host.send_audio_frame(opus, 20000), "authorized Opus send failed");
        pump([&] { return !state->audio.empty(); }, "native receiver never got authorized Opus");
        const std::lock_guard lock(state->mutex);
        check(state->audio.size() == 1 && state->audio.front() == opus, "native Opus payload changed");
    } else {
        check(host.audio_send_bitrate_bps() == 0 && client.audio_receive_bitrate_bps() == 0 &&
              !host.is_audio_open() && !host.send_audio_frame(opus, 20000), "audio possible without host grant");
        const std::lock_guard lock(state->mutex);
        check(state->audio.empty(), "native receiver got Opus without host grant");
    }
#else
    check(host.audio_send_bitrate_bps() == 0 && client.audio_receive_bitrate_bps() == 0 && !host.is_audio_open(),
          "audio negotiated in the no-audio build");
#endif

    client.close();
    host.close();
}
} // namespace

int main() {
    constexpr auto file = wire::kClientFile;
    constexpr auto weak = wire::kClientWeakNetwork;
    const Scenario scenarios[]{
        {"paired, both requested", true, true, true, true, wire::kPairedVersion, file | weak},
        {"paired, both requested but files not advertised", true, false, true, false, wire::kPairedVersion, weak},
        {"paired, neither requested", true, true, false, false, wire::kLegacyVersion, 0},
        {"legacy host, both requested", false, false, true, false, wire::kLegacyVersion, 0},
    };
    for (const auto& scenario : scenarios) {
        try {
            run(scenario);
            std::cout << scenario.name << ": control and audio policy passed\n";
        } catch (const std::exception& e) {
            std::cerr << scenario.name << ": " << e.what() << '\n';
            return 1;
        }
    }
    return 0;
}
