#include "video_encoder.h"

#include "NvEncoder/NvEncoderD3D11.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace remoe {
namespace {

std::uint32_t read_le32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

/**
 * Strips the IVF container the NVENC sample wraps **AV1** frames in.
 *
 * ★ AV1 only. `NvEncoder.cpp` adds the IVF file/frame headers under
 * `encodeGUID == NV_ENC_CODEC_AV1_GUID` and nothing else; HEVC and H.264 come out of the same call
 * as bare Annex-B (parameter sets + slice, start-code separated), which is already what the RTP
 * packetizer wants — so those two must **not** go through this function. Feeding an H.264 frame into
 * it would happily "find" a frame header in the middle of a slice and corrupt it.
 */
std::span<const std::uint8_t> unwrap_av1_ivf(const std::vector<std::uint8_t>& packet) {
    std::size_t offset = 0;
    if (packet.size() >= 4 && packet[0] == 'D' && packet[1] == 'K' &&
        packet[2] == 'I' && packet[3] == 'F') {
        if (packet.size() < 32) {
            throw std::runtime_error("truncated IVF file header from NVENC wrapper");
        }
        offset = 32;
    }
    if (packet.size() < offset + 12) {
        throw std::runtime_error("truncated IVF frame header from NVENC wrapper");
    }
    const std::uint32_t frame_size = read_le32(packet.data() + offset);
    offset += 12;
    if (frame_size != packet.size() - offset) {
        throw std::runtime_error("invalid IVF frame size from NVENC wrapper");
    }
    return {packet.data() + offset, frame_size};
}

bool is_key_picture(NV_ENC_PIC_TYPE type) {
    return type == NV_ENC_PIC_TYPE_IDR || type == NV_ENC_PIC_TYPE_I ||
           type == NV_ENC_PIC_TYPE_SWITCH;
}

/** The NVENC codec GUID for [codec]. */
GUID nvenc_codec_guid(VideoCodec codec) {
    switch (codec) {
        case VideoCodec::H264: return NV_ENC_CODEC_H264_GUID;
        case VideoCodec::H265: return NV_ENC_CODEC_HEVC_GUID;
        case VideoCodec::Av1: return NV_ENC_CODEC_AV1_GUID;
    }
    throw std::invalid_argument("NVENC has no codec GUID for " + std::string(codec_name(codec)));
}

/**
 * The per-codec part of the encoder configuration.
 *
 * The rest of the setup (CBR / const-QP, `gopLength = INFINITE`, `frameIntervalP = 1`,
 * ultra-low-latency tuning) is codec-independent and stays where it was. What differs is where the
 * *sequence parameters* live and how they are repeated: every codec here is configured to emit its
 * parameter sets with each IDR (`repeatSeqHdr` / `repeatSPSPPS`), because a client that joins late —
 * or a decoder that was rebuilt after a resolution change — needs them, and forcing a key frame is
 * the only other way to get them.
 */
void apply_codec_config(VideoCodec codec, NV_ENC_CONFIG& config) {
    switch (codec) {
        case VideoCodec::Av1:
            config.encodeCodecConfig.av1Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            config.encodeCodecConfig.av1Config.repeatSeqHdr = 1;
            break;
        case VideoCodec::H265:
            config.encodeCodecConfig.hevcConfig.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            config.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1;
            break;
        case VideoCodec::H264:
            config.encodeCodecConfig.h264Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            config.encodeCodecConfig.h264Config.repeatSPSPPS = 1;
            break;
    }
}

std::vector<EncodedVideoFrame> convert_packets(VideoCodec codec,
                                               std::vector<NvEncOutputFrame>& packets) {
    std::vector<EncodedVideoFrame> frames;
    frames.reserve(packets.size());
    for (auto& packet : packets) {
        // See unwrap_av1_ivf: only AV1 is container-wrapped.
        const std::span<const std::uint8_t> payload =
            codec == VideoCodec::Av1
                ? unwrap_av1_ivf(packet.frame)
                : std::span<const std::uint8_t>(packet.frame.data(), packet.frame.size());
        EncodedVideoFrame frame;
        frame.data.assign(payload.begin(), payload.end());
        frame.key_frame = is_key_picture(packet.pictureType);
        frames.push_back(std::move(frame));
    }
    return frames;
}

class NvencEncoder final : public VideoEncoder {
public:
    NvencEncoder(VideoCodec codec, ID3D11Device* device, std::uint32_t width,
                 std::uint32_t height, std::uint32_t fps, std::uint32_t bitrate_bps,
                 protocol::VideoRateControl rate_control, std::uint32_t quality)
        : codec_(codec), device_(device),
          encoder_(device, width, height, NV_ENC_BUFFER_FORMAT_ARGB, 0),
          fps_(fps), bitrate_bps_(bitrate_bps), rate_control_(rate_control),
          // Matches the pre-refactor AV1 string exactly ("NVIDIA NVENC hardware AV1"), so the
          // startup/`--check-encoder` log lines stay byte-identical for the codec we already ship.
          name_("NVIDIA NVENC hardware " + std::string(codec_name(codec))) {
        NV_ENC_INITIALIZE_PARAMS init{NV_ENC_INITIALIZE_PARAMS_VER};
        NV_ENC_CONFIG config{NV_ENC_CONFIG_VER};
        init.encodeConfig = &config;
        encoder_.CreateDefaultEncoderParams(&init, nvenc_codec_guid(codec_),
                                            NV_ENC_PRESET_P1_GUID,
                                            NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY);
        init.frameRateNum = fps;
        init.frameRateDen = 1;
        init.enablePTD = 1;
        init.encodeConfig->gopLength = NVENC_INFINITE_GOPLENGTH;
        init.encodeConfig->frameIntervalP = 1;
        if (rate_control == protocol::VideoRateControl::FixedQuality) {
            init.encodeConfig->rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
            init.encodeConfig->rcParams.constQP.qpIntra = quality;
            init.encodeConfig->rcParams.constQP.qpInterP = quality;
            init.encodeConfig->rcParams.constQP.qpInterB = quality;
        } else {
            init.encodeConfig->rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
            init.encodeConfig->rcParams.averageBitRate = bitrate_bps;
            init.encodeConfig->rcParams.maxBitRate = bitrate_bps;
            init.encodeConfig->rcParams.vbvBufferSize = bitrate_bps / fps;
            init.encodeConfig->rcParams.vbvInitialDelay =
                init.encodeConfig->rcParams.vbvBufferSize;
        }
        apply_codec_config(codec_, *init.encodeConfig);
        encoder_.CreateEncoder(&init);
    }

    ~NvencEncoder() override {
        try {
            encoder_.DestroyEncoder();
        } catch (...) {
        }
    }

    ID3D11Texture2D* input_texture() override {
        const NvEncInputFrame* input = encoder_.GetNextInputFrame();
        return static_cast<ID3D11Texture2D*>(input->inputPtr);
    }

    ID3D11Device* device() const noexcept override { return device_; }

    void discard_input() noexcept override {}

    std::vector<EncodedVideoFrame> encode(bool force_key_frame) override {
        NV_ENC_PIC_PARAMS picture{NV_ENC_PIC_PARAMS_VER};
        if (force_key_frame) {
            picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        }
        std::vector<NvEncOutputFrame> packets;
        encoder_.EncodeFrame(packets, &picture);
        return convert_packets(codec_, packets);
    }

    std::vector<EncodedVideoFrame> drain() override {
        std::vector<NvEncOutputFrame> packets;
        encoder_.EndEncode(packets);
        return convert_packets(codec_, packets);
    }

    bool reconfigure_bitrate(std::uint32_t bitrate_bps) override {
        if (rate_control_ != protocol::VideoRateControl::Cbr || bitrate_bps < 1'000'000u) {
            return false;
        }
        if (bitrate_bps == bitrate_bps_) return true;

        NV_ENC_INITIALIZE_PARAMS initialize{NV_ENC_INITIALIZE_PARAMS_VER};
        NV_ENC_CONFIG config{NV_ENC_CONFIG_VER};
        initialize.encodeConfig = &config;
        encoder_.GetInitializeParams(&initialize);
        config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        config.rcParams.averageBitRate = bitrate_bps;
        config.rcParams.maxBitRate = bitrate_bps;
        config.rcParams.vbvBufferSize = bitrate_bps / fps_;
        config.rcParams.vbvInitialDelay = config.rcParams.vbvBufferSize;

        NV_ENC_RECONFIGURE_PARAMS reconfigure{NV_ENC_RECONFIGURE_PARAMS_VER};
        reconfigure.reInitEncodeParams = initialize;
        reconfigure.reInitEncodeParams.encodeConfig = &config;
        // A bitrate-only update does not require an encoder reset or IDR. The
        // NVENC low-latency sample uses the same form; forcing an IDR for every
        // AIMD step creates a large periodic burst and visible stutter.
        if (!encoder_.Reconfigure(&reconfigure)) return false;
        bitrate_bps_ = bitrate_bps;
        return true;
    }

    VideoCodec codec() const noexcept override { return codec_; }

    std::string_view name() const noexcept override { return name_; }

private:
    VideoCodec codec_;
    ID3D11Device* device_;
    NvEncoderD3D11 encoder_;
    std::uint32_t fps_ = 0;
    std::uint32_t bitrate_bps_ = 0;
    protocol::VideoRateControl rate_control_ = protocol::VideoRateControl::Cbr;
    std::string name_;
};

} // namespace

std::unique_ptr<VideoEncoder> create_nvenc_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    return std::make_unique<NvencEncoder>(codec, device, width, height, fps, bitrate_bps,
                                          rate_control, quality);
}

std::unique_ptr<VideoEncoder> create_nvenc_av1_encoder(
    ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    return create_nvenc_encoder(VideoCodec::Av1, device, width, height, fps, bitrate_bps,
                                rate_control, quality);
}

std::vector<VideoCodec> probe_nvenc_encoders(ID3D11Device* device, std::uint32_t width,
                                             std::uint32_t height) {
    std::vector<VideoCodec> available;
    if (device == nullptr) return available;
    // Preference order, so the caller can take the first entry as "the best this machine can do".
    for (const VideoCodec codec : {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264}) {
        try {
            auto encoder = create_nvenc_encoder(codec, device, width, height, 30, 2'000'000,
                                                protocol::VideoRateControl::Cbr, 28);
            std::cout << "  NVENC " << codec_name(codec) << ": available (" << encoder->name()
                      << ")\n";
            available.push_back(codec);
        } catch (const std::exception& error) {
            // Reported, not swallowed: a missing codec has to be explainable from the log alone.
            std::cout << "  NVENC " << codec_name(codec) << ": unavailable — " << error.what()
                      << '\n';
        }
    }
    return available;
}

} // namespace remoe
