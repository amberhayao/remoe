#include "video_decoder.h"

#include "vpl_decoder.h"

#include <stdexcept>
#include <utility>

namespace remoe {

std::unique_ptr<VideoDecoder> make_nv_decoder(VideoCodec, ID3D11Device*,
    VideoDecoder::FrameCallback, std::uint32_t, std::uint32_t);
std::unique_ptr<VideoDecoder> make_mf_decoder(VideoCodec, ID3D11Device*,
    VideoDecoder::FrameCallback, std::uint32_t, std::uint32_t);

namespace {

class OneVplDecoder final : public VideoDecoder {
public:
    OneVplDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback callback,
                  DiagnosticCallback diagnostic)
        : decoder_(codec, device, std::move(callback), std::move(diagnostic)) {}

    void submit(std::span<const std::uint8_t> frame, std::uint64_t timestamp_us) override {
        decoder_.submit(frame, timestamp_us);
    }
    void drain() override { decoder_.drain(); }
    const std::string& implementation_name() const noexcept override {
        return decoder_.implementation_name();
    }

private:
    VplVideoDecoder decoder_;
};

} // namespace

std::unique_ptr<VideoDecoder> create_video_decoder(
    VideoCodec codec, ID3D11Device* device, VideoDecoder::FrameCallback callback,
    VideoDecoder::DiagnosticCallback diagnostic, std::uint32_t width, std::uint32_t height) {
    if (!device) throw std::invalid_argument("Video decoding requires a D3D11 device");

    auto create_vpl = [&](VideoCodec vpl_codec, ID3D11Device* vpl_device,
                          VideoDecoder::FrameCallback vpl_callback, std::uint32_t,
                          std::uint32_t) -> std::unique_ptr<VideoDecoder> {
        return std::make_unique<OneVplDecoder>(vpl_codec, vpl_device, std::move(vpl_callback),
                                                diagnostic);
    };
    std::string failures;
    auto attempt = [&](auto create, const char* name) -> std::unique_ptr<VideoDecoder> {
        try {
            return create(codec, device, callback, width, height);
        } catch (const std::runtime_error& error) {
            const auto failure = std::string(name) + " unavailable: " + error.what();
            if (diagnostic) diagnostic(failure);
            if (!failures.empty()) failures += "; ";
            failures += failure;
            return {};
        }
    };
    if (auto decoder = attempt(make_nv_decoder, "NVDEC")) return decoder;
    if (auto decoder = attempt(make_mf_decoder, "Media Foundation")) return decoder;
    if (auto decoder = attempt(create_vpl, "oneVPL")) return decoder;
    throw std::runtime_error("No " + std::string(video_codec_name(codec)) +
                             " decoder is available: " + failures);
}

} // namespace remoe
