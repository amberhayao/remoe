// Exercise the shipping answerer with an actual peer, no live device or public signaling.
#include "webrtc_transport.h"
#include "opus_audio.h"
#include <rtc/rtc.hpp>
#include <rtc/rtpdepacketizer.hpp>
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
    bool failed = false, video = false, audio = false, control = false;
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

void run(bool consent) {
    const auto state = std::make_shared<State>();
    std::array<float, remoe::kAudioChannels * remoe::kAudioFrameSamples> samples{};
    const auto packet = remoe::OpusAudioEncoder().encode(samples);
    if (packet.empty()) throw std::runtime_error("empty synthetic Opus frame");
    Transport::Configuration serverConfig;
    serverConfig.video_direction = Transport::VideoDirection::SendOnly;
    serverConfig.allow_system_audio_send = consent;
    serverConfig.bind_address = "127.0.0.1";
    Transport::Callbacks cb;
    cb.on_local_description = [state](auto d) { state->post({true, true, d.sdp, d.type}); };
    cb.on_local_candidate = [state](auto c) { state->post({true, false, c.candidate, c.mid}); };
    cb.on_error = [state](auto) { state->mark(state->failed); };
    cb.on_video_open = [state] { state->mark(state->video); };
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
    rtc::Description::Audio audio("1", rtc::Description::Direction::RecvOnly);
    audio.addOpusCodec(111, "minptime=10;stereo=1;maxaveragebitrate=96000");
    auto sound = peer.addTrack(audio);
    sound->setMediaHandler(std::make_shared<rtc::OpusRtpDepacketizer>());
    sound->onFrame([state, packet](rtc::binary bytes, rtc::FrameInfo) {
        if (bytes.size() == packet.size() && std::memcmp(bytes.data(), packet.data(), packet.size()) == 0)
            state->mark(state->audio);
        else state->mark(state->failed);
    });
    auto control = peer.createDataChannel(serverConfig.data_channel_label);
    control->onMessage([state](rtc::message_variant msg) {
        const auto* text = std::get_if<std::string>(&msg);
        if (text && *text == "paired") state->mark(state->control);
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
            if (ev.answer && ev.description) peer.setRemoteDescription(rtc::Description(ev.body, ev.metadata));
            else if (ev.answer) peer.addRemoteCandidate(rtc::Candidate(ev.body, ev.metadata));
            else if (ev.description) host.set_remote_description(ev.body, ev.metadata);
            else host.add_remote_candidate(ev.body, ev.metadata);
            lock.lock();
        }
        if (state->failed) throw std::runtime_error("transport error or changed audio payload");
    };
    pump([&] { return state->video && host.is_open() && control->isOpen() && picture->isOpen(); },
         "video and control must open regardless of audio grant");
    if (!host.send_text("paired")) throw std::runtime_error("control send failed");
    pump([&] { return state->control; }, "control did not reach peer");
    if (consent) {
        pump([&] { return host.is_audio_open() && sound->isOpen(); }, "granted audio did not open");
        if (host.audio_send_bitrate_bps() != 96000 || !host.send_audio_frame(packet, 20000))
            throw std::runtime_error("granted Opus frame rejected");
        pump([&] { return state->audio; }, "Opus frame did not reach peer");
    } else if (host.audio_send_bitrate_bps() || host.is_audio_open() || host.send_audio_frame(packet, 20000)) {
        throw std::runtime_error("audio possible without host grant");
    }
    host.close();
    peer.close();
    std::cout << (consent ? "granted" : "denied") << ": video, control and audio policy passed\n";
}
} // namespace

int main() {
    try { run(false); run(true); }
    catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
    return 0;
}
