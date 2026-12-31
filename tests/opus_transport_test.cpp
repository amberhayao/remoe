#include "direct_connection.h"
#include "opus_audio.h"
#include <windows.h>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <iostream>
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() { try {
    const auto port = static_cast<std::uint16_t>(45000 + GetCurrentProcessId() % 10000);
    remoe::DirectHostListener listener("127.0.0.1", port);
    for (std::uint32_t requested : {6000u, 32000u, 96000u, 192000u, 510000u}) {
    std::mutex mutex;
    std::vector<std::vector<std::uint8_t>> received;
    std::vector<std::uint32_t> timestamps;
    std::atomic_bool stop{false};
    const std::string key(64, 'd');
    remoe::WebRtcTransport::Callbacks host_callbacks;
    host_callbacks.allow_system_audio_send = true;
    auto future = std::async(std::launch::async, [&] {
        return listener.accept(key, std::move(host_callbacks), [&] { return stop.load(); }, {remoe::WebRtcTransport::VideoCodec::Av1});
    });
    remoe::WebRtcTransport::Callbacks callbacks;
    callbacks.receive_audio_bitrate_bps = requested;
    callbacks.on_audio_frame = [&](auto packet, std::uint32_t timestamp) {
        std::lock_guard lock(mutex); received.push_back(std::move(packet)); timestamps.push_back(timestamp);
    };
    auto client = remoe::connect_direct("127.0.0.1", port, key, std::move(callbacks), 10s, {remoe::WebRtcTransport::VideoCodec::Av1});
    auto host = future.get();
    auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!host->is_audio_open() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    require(host->is_audio_open(), "Opus track not opened by real bootstrap");
    require(host->audio_send_bitrate_bps() == requested && client->audio_receive_bitrate_bps() == requested, "SDP bitrate request/answer not honored");
    require(!host->send_audio_frame({}, 0), "Empty packet accepted");
    require(!host->send_audio_frame(std::vector<std::uint8_t>(1276), 0), "Oversize packet accepted");
    remoe::OpusAudioEncoder encoder(host->audio_send_bitrate_bps()); remoe::OpusAudioDecoder decoder;
    auto packet = encoder.encode(std::vector<float>(1920, 0.02f));
    // Cross the 32-bit 48 kHz RTP clock boundary and test exact 960-step increments.
    const std::uint64_t epoch = 89478480000ULL;
    for (int i = 0; i < 4; ++i) {
        require(host->send_audio_frame(packet, epoch + i * 20000ULL), "Audio send failed");
        std::this_thread::sleep_for(20ms);
    }
    deadline = std::chrono::steady_clock::now() + 3s;
    for (;;) {
        { std::lock_guard lock(mutex); if (received.size() == 4) break; }
        require(std::chrono::steady_clock::now() < deadline, "Audio packets not delivered");
        std::this_thread::sleep_for(5ms);
    }
    client->close(); host->close();
    { std::lock_guard lock(mutex);
        for (std::size_t i = 0; i < received.size(); ++i) {
            require(received[i] == packet && decoder.decode(received[i]).size() == 1920, "RTP Opus payload damaged");
            if (i) require(timestamps[i] - timestamps[i-1] == 960, "RTP clock step incorrect");
        }
        require(timestamps.front() > 0xffff0000u && timestamps.back() < 3000, "RTP clock did not wrap");
    }
    require(!host->is_audio_open() && !host->send_audio_frame(packet, 0), "Closed track accepted audio");
    std::cout << "Negotiated and tested Opus " << requested << " bps\n";
    }
    std::cout << "Authenticated direct/WebRTC Opus bitrate negotiation, SRTP payload, RTP wrap and close passed\n";
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; } }
