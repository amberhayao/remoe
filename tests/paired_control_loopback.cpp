// Real local WebRTC control channel: old and new clients, one answerer implementation.
#include "protocol.h"
#include "webrtc_transport.h"
#include <rtc/rtc.hpp>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Transport = remoe::WebRtcTransport;
struct Event { bool answer, description; std::string body, metadata; };
struct State {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Event> signals;
    bool failed = false, video = false, config = false, header = false, ready = false;
    void post(Event e) {
        std::lock_guard guard(mutex);
        signals.push_back(std::move(e));
        changed.notify_one();
    }
    void mark(bool& flag) {
        std::lock_guard guard(mutex);
        flag = true;
        changed.notify_one();
    }
};

void run(std::uint16_t wire, bool files) {
    const auto state = std::make_shared<State>();
    remoe::protocol::ClientConfig config;
    config.version = wire;
    config.flags = wire == 11 ? 0x3bu : (files ? 0x7fbu : 0x17bu);
    Transport::Configuration serverConfig;
    serverConfig.video_direction = Transport::VideoDirection::SendOnly;
    serverConfig.paired_control = true;
    serverConfig.paired_file = files;
    serverConfig.bind_address = "127.0.0.1";
    Transport::Callbacks cb;
    cb.on_local_description = [state](auto d) { state->post({true, true, d.sdp, d.type}); };
    cb.on_local_candidate = [state](auto c) { state->post({true, false, c.candidate, c.mid}); };
    cb.on_error = [state](auto) { state->mark(state->failed); };
    cb.on_video_open = [state] { state->mark(state->video); };
    cb.on_binary = [state, config](const auto& data) {
        using namespace remoe::protocol;
        if (data.size() == sizeof(ClientConfig)) {
            auto expected = config;
            expected.version = kVersion;
            if (!std::memcmp(data.data(), &expected, sizeof(expected))) { state->mark(state->config); return; }
        } else if (data.size() == sizeof(StreamReady)) {
            StreamReady ack;
            if (!std::memcmp(data.data(), &ack, sizeof(ack))) { state->mark(state->ready); return; }
        }
        state->mark(state->failed);
    };
    Transport host(serverConfig, std::move(cb));
    rtc::Configuration clientConfig;
    clientConfig.bindAddress = "127.0.0.1";
    clientConfig.disableAutoNegotiation = true;
    rtc::PeerConnection peer(clientConfig);
    peer.onLocalDescription([state](auto d) { state->post({false, true, std::string(d), d.typeString()}); });
    peer.onLocalCandidate([state](auto c) { state->post({false, false, std::string(c), c.mid()}); });
    rtc::Description::Video video("0", rtc::Description::Direction::RecvOnly);
    video.addAV1Codec(96);
    auto picture = peer.addTrack(video);
    remoe::protocol::StreamHeader stream;
    stream.width = 3440; stream.height = 1440; stream.fps_num = 60; stream.bitrate_bps = 20000000;
    auto control = peer.createDataChannel(serverConfig.data_channel_label);
    control->onMessage([state, stream, wire](rtc::message_variant message) {
        const auto* payload = std::get_if<rtc::binary>(&message);
        auto expected = stream;
        expected.version = wire;
        if (payload && payload->size() == sizeof(expected) &&
            std::memcmp(payload->data(), &expected, sizeof(expected)) == 0) state->mark(state->header);
        else state->mark(state->failed);
    });
    host.start();
    peer.setLocalDescription();
    auto pump = [&](auto done, const char* why) {
        const auto limit = std::chrono::steady_clock::now() + 8s;
        std::unique_lock lock(state->mutex);
        while (!done() && !state->failed) {
            if (std::chrono::steady_clock::now() >= limit) throw std::runtime_error(why);
            if (state->signals.empty()) { state->changed.wait_for(lock, 25ms); continue; }
            auto ev = std::move(state->signals.front());
            state->signals.pop_front();
            lock.unlock();
            if (ev.answer && ev.description) {
                const auto beforeMedia = ev.body.substr(0, ev.body.find("m="));
                const auto marker = beforeMedia.find("a=x-remoe-paired:12\r\n");
                if (marker == std::string::npos || beforeMedia.find("a=x-remoe-adaptation:1\r\n") == std::string::npos ||
                (beforeMedia.find("a=x-remoe-file:FCLP\r\n") != std::string::npos) != files)
                    throw std::runtime_error("invalid SDP capability advertisement");
                peer.setRemoteDescription(rtc::Description(ev.body, ev.metadata));
            }
            else if (ev.answer) peer.addRemoteCandidate(rtc::Candidate(ev.body, ev.metadata));
            else if (ev.description) host.set_remote_description(ev.body, ev.metadata);
            else host.add_remote_candidate(ev.body, ev.metadata);
            lock.lock();
        }
        if (state->failed) throw std::runtime_error("unexpected paired-control message");
    };
    pump([&] { return state->video && host.is_open() && control->isOpen() && picture->isOpen(); },
         "control or video not ready");
    control->send(reinterpret_cast<const rtc::byte*>(&config), sizeof(config));
    pump([&] { return state->config; }, "configuration never reached answerer");
    if (host.paired_version() != wire || host.paired_client_flags() != config.flags)
        throw std::runtime_error("wrong negotiated version or flags");
    if (!host.send_binary({reinterpret_cast<const std::uint8_t*>(&stream), sizeof(stream)}))
        throw std::runtime_error("stream header rejected");
    pump([&] { return state->header; }, "bad wire version or desktop size in stream header");
    remoe::protocol::StreamReady ready;
    ready.version = wire;
    control->send(reinterpret_cast<const rtc::byte*>(&ready), sizeof(ready));
    pump([&] { return state->ready; }, "ready never reached host");
    host.close();
    peer.close();
    std::cout << "Wire v" << wire << " files=" << files << " OK\n";
}
} // namespace

int main() {
    try { run(11, false); run(12, false); run(12, true); }
    catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
    return 0;
}
