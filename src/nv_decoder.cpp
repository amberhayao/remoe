#include "video_decoder.h"

#include <stdexcept>

#if defined(REMOE_HAS_NVDEC)
#include "video_delay_load.h"
#include "video_upload.h"

#include <cuda.h>
#include "NvDecoder/NvDecoder.h"

#include <limits>
#include <utility>

// Required by the existing Video Codec SDK sample implementation.
simplelogger::Logger* logger = nullptr;
#endif

namespace remoe {

#if defined(REMOE_HAS_NVDEC)
namespace {

void check_cuda(CUresult status, const char* operation) {
    if (status != CUDA_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed: " + std::to_string(status));
    }
}

cudaVideoCodec nv_codec(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::H264: return cudaVideoCodec_H264;
    case VideoCodec::H265: return cudaVideoCodec_HEVC;
    case VideoCodec::AV1: return cudaVideoCodec_AV1;
    }
    throw std::invalid_argument("Unsupported NVDEC codec");
}

class CudaContext {
public:
    explicit CudaContext(CUdevice device) {
        check_cuda(cuCtxCreate(&context_, 0, device), "cuCtxCreate");
        CUcontext active{};
        const auto result = cuCtxPopCurrent(&active);
        if (result != CUDA_SUCCESS) {
            cuCtxDestroy(context_);
            check_cuda(result, "cuCtxPopCurrent");
        }
    }
    ~CudaContext() { cuCtxDestroy(context_); }
    CudaContext(const CudaContext&) = delete;
    CudaContext& operator=(const CudaContext&) = delete;
    CUcontext get() const noexcept { return context_; }

private:
    CUcontext context_{};
};

class CudaContextScope {
public:
    explicit CudaContextScope(CUcontext context) {
        check_cuda(cuCtxPushCurrent(context), "cuCtxPushCurrent");
    }
    ~CudaContextScope() {
        CUcontext active{};
        cuCtxPopCurrent(&active);
    }
    CudaContextScope(const CudaContextScope&) = delete;
    CudaContextScope& operator=(const CudaContextScope&) = delete;
};

class NvidiaDecoder final : public VideoDecoder {
public:
    NvidiaDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback output,
                  std::uint32_t width, std::uint32_t height)
        : upload_(device), output_(std::move(output)) {
        static const bool loaded = [] {
            require_system_delay_library(L"nvcuda.dll", "nvcuda.dll");
            require_system_delay_library(L"nvcuvid.dll", "nvcuvid.dll");
            return true;
        }();
        (void)loaded;
        check_cuda(cuInit(0), "cuInit");
        int count = 0;
        check_cuda(cuDeviceGetCount(&count), "cuDeviceGetCount");

        const auto type = nv_codec(codec);
        std::string failure = "No CUDA device supports the requested codec and dimensions";
        for (int i = 0; i < count; ++i) {
            try {
                CUdevice gpu{};
                check_cuda(cuDeviceGet(&gpu, i), "cuDeviceGet");
                auto context = std::make_unique<CudaContext>(gpu);
                const CudaContextScope current(context->get());
                CUVIDDECODECAPS caps{};
                caps.eCodecType = type;
                caps.eChromaFormat = cudaVideoChromaFormat_420;
                check_cuda(cuvidGetDecoderCaps(&caps), "cuvidGetDecoderCaps");
                if (!caps.bIsSupported || !(caps.nOutputFormatMask & (1u << cudaVideoSurfaceFormat_NV12)) ||
                    width > caps.nMaxWidth || height > caps.nMaxHeight ||
                    (static_cast<std::uint64_t>(width + 15) / 16) * ((height + 15) / 16) > caps.nMaxMBCount) {
                    continue;
                }
                char name[128]{};
                check_cuda(cuDeviceGetName(name, sizeof(name), gpu), "cuDeviceGetName");
                name_ = std::string("NVIDIA NVDEC (") + name + ")";
                decoder_ = std::make_unique<NvDecoder>(context->get(), false, type, true, false,
                    nullptr, nullptr, false, 0, 0, 1'000'000);
                context_ = std::move(context);
                return;
            } catch (const std::exception& error) {
                failure = error.what();
            }
        }
        throw std::runtime_error(failure);
    }

    void submit(std::span<const std::uint8_t> frame, std::uint64_t timestamp_us) override {
        if (frame.empty()) return;
        if (frame.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            timestamp_us > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            throw std::runtime_error("NVDEC input exceeds supported limits");
        }
        emit(decoder_->Decode(frame.data(), static_cast<int>(frame.size()), 0,
                              static_cast<std::int64_t>(timestamp_us)));
    }

    void drain() override { emit(decoder_->Decode(nullptr, 0, CUVID_PKT_ENDOFSTREAM, 0)); }
    const std::string& implementation_name() const noexcept override { return name_; }

private:
    void emit(int frames) {
        for (int i = 0; i < frames; ++i) {
            std::int64_t timestamp = 0;
            const auto* bytes = decoder_->GetFrame(&timestamp);
            if (!bytes || !output_) continue;
            const auto surface = decoder_->GetOutputFormat();
            DXGI_FORMAT format;
            if (surface == cudaVideoSurfaceFormat_NV12) {
                format = DXGI_FORMAT_NV12;
            } else if (surface == cudaVideoSurfaceFormat_P016 && decoder_->GetBitDepth() == 10) {
                format = DXGI_FORMAT_P010;
            } else {
                throw std::runtime_error("NVDEC output is not NV12 or P010");
            }
            const auto width = static_cast<std::uint32_t>(decoder_->GetDecodeWidth());
            const auto height = static_cast<std::uint32_t>(decoder_->GetHeight());
            const auto pitch = static_cast<std::size_t>(decoder_->GetWidth()) * decoder_->GetBPP();
            auto* texture = upload_.upload({bytes, static_cast<std::size_t>(decoder_->GetFrameSize())},
                                          pitch, width, height, format);
            output_(texture, width, height, timestamp >= 0 ? static_cast<std::uint64_t>(timestamp) : 0);
        }
    }

    VideoUpload upload_;
    FrameCallback output_;
    std::string name_;
    std::unique_ptr<CudaContext> context_;
    std::unique_ptr<NvDecoder> decoder_;
};

} // namespace
#endif

std::unique_ptr<VideoDecoder> make_nv_decoder(VideoCodec codec, ID3D11Device* device,
    VideoDecoder::FrameCallback output, std::uint32_t width, std::uint32_t height) {
#if defined(REMOE_HAS_NVDEC)
    return std::make_unique<NvidiaDecoder>(codec, device, std::move(output), width, height);
#else
    (void)codec;
    (void)device;
    (void)output;
    (void)width;
    (void)height;
    throw std::runtime_error("NVDEC was not built");
#endif
}

} // namespace remoe
