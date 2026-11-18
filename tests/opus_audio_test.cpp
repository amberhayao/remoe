#include "opus_audio.h"
#include "audio_jitter_buffer.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace remoe;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F fn) { bool bad = false; try { fn(); } catch (const std::exception&) { bad = true; } require(bad, "Invalid input accepted"); }
int main() { try {
    OpusAudioEncoder encoder; OpusAudioDecoder decoder;
    std::vector<float> input(kAudioFrameSamples * kAudioChannels);
    double energy = 0; std::size_t bytes = 0;
    for (int frame = 0; frame < 100; ++frame) {
        for (int i = 0; i < kAudioFrameSamples; ++i) {
            input[2*i] = 0.2f * std::sin(static_cast<float>((frame * 960 + i) * 0.057595865));
            input[2*i+1] = 0.1f * std::sin(static_cast<float>((frame * 960 + i) * 0.086393798));
        }
        auto packet = encoder.encode(input);
        require(!packet.empty() && packet.size() <= kAudioMaxPacketBytes, "Packet size invalid");
        bytes += packet.size();
        auto output = decoder.decode(packet);
        require(output.size() == input.size(), "Wrong decoded sample count");
        for (float value : output) { require(std::isfinite(value), "Nonfinite output"); energy += value * value; }
    }
    require(energy > 100, "Decoded sine is silent");
    require(bytes < 40000, "Unexpected audio bandwidth");
    require(decoder.decode({}).size() == input.size(), "PLC duration incorrect");
    rejects([&] { (void)encoder.encode(std::span<const float>(input.data(), 2)); });
    rejects([&] { (void)decoder.decode(std::vector<std::uint8_t>(1276)); });
    rejects([&] { (void)decoder.decode(std::vector<std::uint8_t>{255}); });
    rejects([] { OpusAudioEncoder invalid(5999); });
    rejects([] { OpusAudioEncoder invalid(510001); });
    auto parse = [](std::vector<std::string> values) { return opus_bitrate_from_fmtp(values); };
    require(parse({}) == 96000 && parse({"stereo=1"}) == 96000, "Legacy SDP default broken");
    require(parse({"minptime=10; maxaveragebitrate = 32000 ;stereo=1"}) == 32000, "SDP bitrate not parsed");
    for (const auto* text : {"0", "5999", "510001", "-1", "32000bad", "99999999999999999999", ""})
        require(!parse({std::string("maxaveragebitrate=") + text}), "Invalid SDP bitrate accepted");
    require(parse({"MAXAVERAGEBITRATE=6000"}) == 6000, "Case-insensitive cap ignored");
    require(!parse({"maxaveragebitrate=32000;MAXAVERAGEBITRATE=96000"}), "Duplicate cap accepted");
    require(!parse({"maxaveragebitrate=32000", "maxaveragebitrate=32000"}), "Duplicate lines accepted");
    std::size_t low_bytes=0, high_bytes=0;
    for (std::uint32_t rate : {6000u, 32000u, 96000u, 192000u, 510000u}) {
        OpusAudioEncoder selected(rate); OpusAudioDecoder selected_decoder;
        std::size_t total=0;
        for (int i=0; i<100; ++i) {
            auto packet=selected.encode(input); total+=packet.size();
            require(packet.size()<=1275 && selected_decoder.decode(packet).size()==1920, "Selected-rate codec failed");
        }
        if(rate==32000) low_bytes=total;
        if(rate==192000) high_bytes=total;
    }
    require(low_bytes*2 < high_bytes, "Requested bitrate did not affect encoded bandwidth");
    AudioJitterBuffer jitter;
    auto push = [&](std::uint32_t ts) { return jitter.push({ts, {1}}); };
    require(!jitter.pop(), "Empty jitter not idle");
    push(960); require(!jitter.pop(), "Missing startup cushion"); push(0);
    require(!push(960), "Duplicate accepted");
    require(jitter.pop()->timestamp == 0 && jitter.pop()->timestamp == 960, "Reordering failed");
    require(!push(0), "Late packet accepted");
    push(2880); auto lost = jitter.pop();
    require(lost && lost->timestamp == 1920 && lost->bytes.empty(), "Missing frame not concealed");
    require(!jitter.pop()->bytes.empty(), "Frame after loss not recovered");
    for (int i = 0; i < 6; ++i) (void)jitter.pop();
    require(!jitter.pop(), "PLC is unbounded");
    jitter.clear(); const std::uint32_t wrap = 0xfffffc40u;
    push(wrap + 960); push(wrap);
    require(jitter.pop()->timestamp == wrap && jitter.pop()->timestamp == wrap + 960, "Wrap reorder failed");
    jitter.clear(); for (unsigned i = 0; i < 1000; ++i) { push(i * 960); require(jitter.size() <= 6, "Unbounded queue"); }
    require(jitter.pop()->timestamp >= 990 * 960, "Stale burst retained");
    jitter.clear(); push(0); push(960); (void)jitter.pop(); (void)jitter.pop(); push(3001);
    require(jitter.pop()->timestamp == 3001, "Discontinuity did not resync");
    require(!jitter.push({0, {}}) && !jitter.push({0, std::vector<std::uint8_t>(1276)}), "Invalid packet queued");
    std::cout << "Opus roundtrip, bandwidth, PLC, malformed inputs, jitter loss/reorder/wrap/bounds passed\n";
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; } }
