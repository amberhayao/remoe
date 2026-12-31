#include "opus_audio.h"
#include <opus.h>
#include <array>
#include <iostream>
#include <stdexcept>

int main() {
    using namespace remoe;
    OpusAudioEncoder encoder(kDefaultOpusBitrate);
    const std::array<float, kAudioChannels * kAudioFrameSamples> silence{};
    const auto packet = encoder.encode(silence);
    if (packet.empty() || packet.size() > kAudioMaxPacketBytes ||
        opus_packet_get_nb_samples(packet.data(), static_cast<opus_int32>(packet.size()), kAudioSampleRate) !=
            kAudioFrameSamples) {
        std::cerr << "Expected one valid 20 ms Opus packet\n";
        return 1;
    }
    try {
        (void)encoder.encode(std::span<const float>(silence).first(silence.size() - 1));
        std::cerr << "Invalid PCM shape was accepted\n";
        return 1;
    } catch (const std::invalid_argument&) {}
    try {
        OpusAudioEncoder bad(kMinOpusBitrate - 1);
        std::cerr << "Invalid bitrate was accepted\n";
        return 1;
    } catch (const std::invalid_argument&) {}
    std::cout << "3 system audio encoder assertions passed\n";
}
