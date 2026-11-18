#include "opus_audio.h"
#include <opus.h>
#include <stdexcept>
#include <string>
namespace remoe {
namespace {
void check(int result) {
    if (result < 0) throw std::runtime_error(std::string("Opus: ") + opus_strerror(result));
}
}
struct OpusAudioEncoder::Impl {
    OpusEncoder* value = nullptr;
    ~Impl() { if (value) opus_encoder_destroy(value); }
};
OpusAudioEncoder::OpusAudioEncoder(std::uint32_t bitrate_bps) : impl_(std::make_unique<Impl>()) {
    if (!valid_opus_bitrate(bitrate_bps)) throw std::invalid_argument("Opus bitrate must be 6000..510000 bps");
    int error = 0;
    impl_->value = opus_encoder_create(kAudioSampleRate, kAudioChannels, OPUS_APPLICATION_AUDIO, &error);
    check(error);
    check(opus_encoder_ctl(impl_->value, OPUS_SET_BITRATE(static_cast<int>(bitrate_bps))));
    check(opus_encoder_ctl(impl_->value, OPUS_SET_VBR(1)));
    check(opus_encoder_ctl(impl_->value, OPUS_SET_VBR_CONSTRAINT(1)));
    check(opus_encoder_ctl(impl_->value, OPUS_SET_COMPLEXITY(5)));
}
OpusAudioEncoder::~OpusAudioEncoder() = default;
std::vector<std::uint8_t> OpusAudioEncoder::encode(std::span<const float> stereo) {
    if (stereo.size() != kAudioFrameSamples * kAudioChannels)
        throw std::invalid_argument("Opus requires 20 ms of 48 kHz stereo PCM");
    std::vector<std::uint8_t> packet(kAudioMaxPacketBytes);
    const int size = opus_encode_float(impl_->value, stereo.data(), kAudioFrameSamples,
                                       packet.data(), static_cast<opus_int32>(packet.size()));
    check(size);
    packet.resize(size);
    return packet;
}
struct OpusAudioDecoder::Impl {
    OpusDecoder* value = nullptr;
    ~Impl() { if (value) opus_decoder_destroy(value); }
};
OpusAudioDecoder::OpusAudioDecoder() : impl_(std::make_unique<Impl>()) {
    int error = 0;
    impl_->value = opus_decoder_create(kAudioSampleRate, kAudioChannels, &error);
    check(error);
}
OpusAudioDecoder::~OpusAudioDecoder() = default;
std::vector<float> OpusAudioDecoder::decode(std::span<const std::uint8_t> packet) {
    if (packet.size() > kAudioMaxPacketBytes) throw std::invalid_argument("Oversized Opus packet");
    if (!packet.empty() && opus_packet_get_nb_samples(packet.data(), static_cast<opus_int32>(packet.size()),
                                                     kAudioSampleRate) != kAudioFrameSamples)
        throw std::invalid_argument("Expected a 20 ms Opus packet");
    std::vector<float> pcm(kAudioFrameSamples * kAudioChannels);
    const int samples = opus_decode_float(impl_->value, packet.empty() ? nullptr : packet.data(),
        static_cast<opus_int32>(packet.size()), pcm.data(), kAudioFrameSamples, 0);
    check(samples);
    pcm.resize(samples * kAudioChannels);
    return pcm;
}
} // namespace remoe
