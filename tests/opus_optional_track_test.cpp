#include "opus_audio.h"
#include "webrtc_transport.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace std::chrono_literals;
using Transport = remoe::WebRtcTransport;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Signaling {
    std::mutex mutex;
    std::optional<Transport::LocalDescription> description;
    std::vector<Transport::IceCandidate> candidates;
    std::atomic_bool error{false};
    Transport::Callbacks callbacks() {
        Transport::Callbacks result;
        result.on_local_description = [this](auto value) {
            std::lock_guard lock(mutex);
            description = std::move(value);
        };
        result.on_local_candidate = [this](auto value) {
            std::lock_guard lock(mutex);
            candidates.push_back(std::move(value));
        };
        result.on_error = [this](std::string) { error = true; };
        return result;
    }
    Transport::LocalDescription wait_description() {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline && !error) {
            {
                std::lock_guard lock(mutex);
                if (description) return *description;
            }
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error("No local description");
    }
    void drain_candidates(Transport& target) {
        std::vector<Transport::IceCandidate> pending;
        {
            std::lock_guard lock(mutex);
            pending.swap(candidates);
        }
        for (const auto& candidate : pending) {
            require(candidate.candidate.find(" 127.0.0.1 ") != std::string::npos, "Candidate is not loopback");
            target.add_remote_candidate(candidate.candidate, candidate.mid);
        }
    }
};

enum class Case { NoOffer, HostSilent, InvalidOffer, InvalidAnswer, Selected };
void run_case(Case test) {
    constexpr std::uint32_t requested = 192000;
    const bool offered = test != Case::NoOffer;
    Signaling host_signal, client_signal;
    Transport::Configuration host_config, client_config;
    host_config.bind_address = client_config.bind_address = "127.0.0.1";
    client_config.role = Transport::Role::Offerer;
    host_config.allow_system_audio_send = test != Case::HostSilent;
    std::atomic_bool received_control{false}, received_audio{false};
    auto host_callbacks = host_signal.callbacks();
    host_callbacks.on_text = [&](std::string value) { received_control = value == "ping"; };
    auto client_callbacks = client_signal.callbacks();
    client_callbacks.receive_audio_bitrate_bps = offered ? requested : 0;
    client_callbacks.on_audio_frame = [&](auto packet, auto) { received_audio = !packet.empty(); };
    Transport host(host_config, std::move(host_callbacks)), client(client_config, std::move(client_callbacks));
    host.start();
    client.start();
    auto offer = client_signal.wait_description();
    require((offer.sdp.find("m=audio ") != std::string::npos) == offered, "Unexpected audio offer");
    constexpr std::string_view cap = "maxaveragebitrate=192000";
    if (test == Case::InvalidOffer) offer.sdp.replace(offer.sdp.find(cap), cap.size(), "maxaveragebitrate=5999");
    host.set_remote_description(offer.sdp, offer.type);
    auto answer = host_signal.wait_description();
    const bool accepted = test == Case::Selected || test == Case::InvalidAnswer;
    require((answer.sdp.find("m=audio 0 ") != std::string::npos) == (offered && !accepted), "Expected rejected audio m-line");
    if (test == Case::InvalidAnswer) answer.sdp.replace(answer.sdp.find(cap), cap.size(), "maxaveragebitrate=510000");
    client.set_remote_description(answer.sdp, answer.type);
    auto deadline = std::chrono::steady_clock::now() + 5s;
    while ((!host.is_open() || !client.is_open() || (accepted && !host.is_audio_open())) &&
           std::chrono::steady_clock::now() < deadline && !host_signal.error && !client_signal.error) {
        client_signal.drain_candidates(host);
        host_signal.drain_candidates(client);
        std::this_thread::sleep_for(5ms);
    }
    require(host.is_open() && client.is_open(), "Optional audio broke the control channel");
    require(client.send_text("ping"), "Could not send control after answer");
    require(host.audio_send_bitrate_bps() == (accepted ? requested : 0), "Wrong host selection");
    require(client.audio_receive_bitrate_bps() == (test == Case::Selected ? requested : 0), "Wrong client selection");
    // is_audio_open() tracks the local sender. Receive negotiation is checked above,
    // and actual inbound Opus delivery (including rejection) is verified below.
    require(!client.is_audio_open(), "Receive-only client unexpectedly opened an audio sender");
    remoe::OpusAudioEncoder encoder;
    const auto packet = encoder.encode(std::vector<float>(1920, 0.02f));
    require(host.send_audio_frame(packet, 20000) == accepted, "Wrong host audio open state");
    deadline = std::chrono::steady_clock::now() + 2s;
    while ((!received_control || (test == Case::Selected && !received_audio)) &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    require(received_control, "Control was not delivered");
    if (test == Case::InvalidAnswer) std::this_thread::sleep_for(100ms);
    require(received_audio == (test == Case::Selected), "Unexpected Opus delivery");
    require(!host_signal.error && !client_signal.error, "Audio emitted a session error");
}

} // namespace

int main() {
    try {
        for (const auto test : {Case::NoOffer, Case::HostSilent, Case::InvalidOffer, Case::InvalidAnswer, Case::Selected})
            run_case(test);
        std::cout << "Loopback optional Opus offer, refusal, invalid answer and 192 kbps payload passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
