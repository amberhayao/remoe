#include "video_encoder.h"
#include "h264_profile.h"

#include "NvEncoder/NvEncoderD3D11.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace remoe {
namespace {

template <typename Operation>
decltype(auto) run_nvenc_operation(Operation operation) {
    try {
        return operation();
    } catch (const NVENCException& error) {
        switch (error.getErrorCode()) {
        case NV_ENC_ERR_NO_ENCODE_DEVICE:
        case NV_ENC_ERR_DEVICE_NOT_EXIST:
        case NV_ENC_ERR_ENCODER_NOT_INITIALIZED:
        case NV_ENC_ERR_GENERIC:
            throw EncoderSessionFailure(error.what());
        default:
            throw;
        }
    }
}

std::uint32_t read_le32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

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

std::vector<EncodedVideoFrame> convert_packets(VideoCodec codec, std::vector<NvEncOutputFrame>& packets) {
    std::vector<EncodedVideoFrame> frames;
    frames.reserve(packets.size());
    for (auto& packet : packets) {
        const auto payload = codec == VideoCodec::AV1 ? unwrap_av1_ivf(packet.frame) :
            std::span<const std::uint8_t>(packet.frame);
        EncodedVideoFrame frame;
        frame.data.assign(payload.begin(), payload.end());
        frame.key_frame = is_key_picture(packet.pictureType);
        frames.push_back(std::move(frame));
    }
    return frames;
}

GUID codec_guid(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::AV1: return NV_ENC_CODEC_AV1_GUID;
    case VideoCodec::H265: return NV_ENC_CODEC_HEVC_GUID;
    case VideoCodec::H264: return NV_ENC_CODEC_H264_GUID;
    }
    throw std::invalid_argument("Unsupported NVENC codec");
}

class NvencEncoder final : public VideoEncoder {
public:
    NvencEncoder(VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
                    std::uint32_t fps, std::uint32_t bitrate_bps,
                    protocol::VideoRateControl rate_control, std::uint32_t quality)
        : codec_(codec), device_(device), encoder_(device, width, height, NV_ENC_BUFFER_FORMAT_ARGB, 0),
          fps_(fps), bitrate_bps_(bitrate_bps), rate_control_(rate_control) {
        NV_ENC_INITIALIZE_PARAMS init{NV_ENC_INITIALIZE_PARAMS_VER};
        NV_ENC_CONFIG config{NV_ENC_CONFIG_VER};
        init.encodeConfig = &config;
        encoder_.CreateDefaultEncoderParams(&init, codec_guid(codec_),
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
        switch (codec_) {
        case VideoCodec::AV1:
            config.encodeCodecConfig.av1Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            config.encodeCodecConfig.av1Config.repeatSeqHdr = 1;
            break;
        case VideoCodec::H265:
            config.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
            config.encodeCodecConfig.hevcConfig.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            config.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1;
            break;
        case VideoCodec::H264:
            config.profileGUID = NV_ENC_H264_PROFILE_BASELINE_GUID;
            config.encodeCodecConfig.h264Config.entropyCodingMode = NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC;
            config.encodeCodecConfig.h264Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            config.encodeCodecConfig.h264Config.repeatSPSPPS = 1;
            break;
        }
        encoder_.CreateEncoder(&init);
        if (codec_ == VideoCodec::H264) {
            std::vector<std::uint8_t> sequence;
            encoder_.GetSequenceParams(sequence);
            profile_level_id_ = h264_profile_level_id(sequence);
            if (!h264_constrained_baseline(profile_level_id_))
                throw std::runtime_error("NVENC H.264 did not produce a constrained-baseline SPS");
        }
    }

    ~NvencEncoder() override {
        try {
            encoder_.DestroyEncoder();
        } catch (...) {
        }
    }

    ID3D11Texture2D* input_texture() override {
        const NvEncInputFrame* input = run_nvenc_operation([&] { return encoder_.GetNextInputFrame(); });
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
        run_nvenc_operation([&] { encoder_.EncodeFrame(packets, &picture); });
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
        if (!run_nvenc_operation([&] { return encoder_.Reconfigure(&reconfigure); })) return false;
        bitrate_bps_ = bitrate_bps;
        return true;
    }

    HardwareEncoderBackend backend() const noexcept override { return HardwareEncoderBackend::Nvenc; }
    std::string_view name() const noexcept override {
        switch (codec_) {
        case VideoCodec::AV1: return "NVIDIA NVENC hardware AV1";
        case VideoCodec::H265: return "NVIDIA NVENC hardware H.265";
        case VideoCodec::H264: return "NVIDIA NVENC hardware H.264";
        }
        return {};
    }
    std::uint32_t profile_level_id() const noexcept override { return profile_level_id_; }

private:
    VideoCodec codec_;
    std::uint32_t profile_level_id_ = 0;
    ID3D11Device* device_;
    NvEncoderD3D11 encoder_;
    std::uint32_t fps_ = 0;
    std::uint32_t bitrate_bps_ = 0;
    protocol::VideoRateControl rate_control_ = protocol::VideoRateControl::Cbr;
};

} // namespace

std::unique_ptr<VideoEncoder> create_nvenc_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control, std::uint32_t quality) {
    return std::make_unique<NvencEncoder>(
        codec, device, width, height, fps, bitrate_bps, rate_control, quality);
}

} // namespace remoe
