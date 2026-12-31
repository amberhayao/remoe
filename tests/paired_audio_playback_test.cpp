#include "audio_jitter_buffer.h"
#include "opus_audio.h"
#include "windows_audio.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace remoe;

static_assert(std::is_constructible_v<AudioPlayback, AudioLog>);
static_assert(std::is_same_v<decltype(&AudioPlayback::enqueue),
                             void (AudioPlayback::*)(std::vector<std::uint8_t>, std::uint32_t)>);

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void test_decode() {
    OpusAudioEncoder encoder;
    OpusAudioDecoder decoder;
    std::vector<float> input(kAudioFrameSamples * kAudioChannels);
    double energy = 0;
    for (int frame = 0; frame < 12; ++frame) {
        for (int i = 0; i < kAudioFrameSamples; ++i) {
            const auto time = static_cast<float>(frame * kAudioFrameSamples + i);
            input[2 * i] = 0.2f * std::sin(time * 0.057595865f);
            input[2 * i + 1] = 0.1f * std::sin(time * 0.086393798f);
        }
        const auto packet = encoder.encode(input);
        require(!packet.empty() && packet.size() <= kAudioMaxPacketBytes, "invalid encoded packet size");
        const auto pcm = decoder.decode(packet);
        require(pcm.size() == input.size(), "incorrect decoded frame length");
        for (const auto sample : pcm) {
            require(std::isfinite(sample), "non-finite decoded sample");
            energy += sample * sample;
        }
    }
    require(energy > 10, "decoded synthetic tone is silent");
    const auto concealed = decoder.decode({});
    require(concealed.size() == input.size(), "incorrect PLC frame length");
    for (const auto sample : concealed) require(std::isfinite(sample), "non-finite PLC sample");
    for (const auto& packet : {std::vector<std::uint8_t>(kAudioMaxPacketBytes + 1),
                               std::vector<std::uint8_t>{255}}) {
        bool rejected = false;
        try { (void)decoder.decode(packet); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid Opus input was not rejected");
    }
}

void test_jitter() {
    AudioJitterBuffer jitter;
    const auto push = [&](std::uint32_t timestamp) { return jitter.push({timestamp, {1}}); };
    const auto expect = [&](std::uint32_t timestamp, bool missing) {
        const auto packet = jitter.pop();
        require(packet && packet->timestamp == timestamp && packet->bytes.empty() == missing,
                "unexpected jitter-buffer result");
    };
    require(!jitter.pop(), "empty buffer is not idle");
    require(push(960) && !jitter.pop(), "missing playout startup cushion");
    require(push(0) && !push(960), "duplicate or reordering handling failed");
    expect(0, false);
    expect(960, false);
    require(!push(0), "stale packet accepted");
    require(push(2880), "next valid packet rejected");
    expect(1920, true);
    expect(2880, false);
    for (std::uint32_t n = 0; n < 5; ++n) expect(3840 + n * 960, true);
    require(!jitter.pop() && !jitter.pop(), "PLC did not return to idle");

    jitter.clear();
    constexpr std::uint32_t before_wrap = 0xfffffc40u;
    require(push(0) && push(before_wrap), "wraparound enqueue failed");
    expect(before_wrap, false);
    expect(0, false);
    require(push(3001), "discontinuous packet rejected");
    expect(3001, false);

    jitter.clear();
    require(!jitter.push({0, {}}) &&
            !jitter.push({0, std::vector<std::uint8_t>(kAudioMaxPacketBytes + 1)}),
            "invalid payload entered the queue");
    for (std::uint32_t i = 0; i < 1000; ++i)
        require(push(i * 960) && jitter.size() <= 6, "jitter buffer was not bounded");
    const auto first = jitter.pop();
    require(first && first->timestamp >= 990 * 960, "old packets survived overflow");
}

} // namespace

int main() {
    try {
        test_decode();
        test_jitter();
        std::cout << "Synthetic Opus decode, PLC and jitter checks passed" << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
