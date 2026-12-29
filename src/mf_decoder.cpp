#include "video_decoder.h"

#include "video_delay_load.h"
#include "video_upload.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace remoe {
namespace {

using Microsoft::WRL::ComPtr;

void check_mf(HRESULT status, const char* operation) {
    if (FAILED(status)) {
        throw std::runtime_error(std::string(operation) + " failed: HRESULT " + std::to_string(status));
    }
}

const GUID& mf_codec(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::H264: return MFVideoFormat_H264;
    case VideoCodec::H265: return MFVideoFormat_HEVC;
    case VideoCodec::AV1: return MFVideoFormat_AV1;
    }
    throw std::invalid_argument("Unsupported Media Foundation codec");
}

class MediaFoundationScope {
public:
    MediaFoundationScope() {
#ifdef _MSC_VER
        static const bool loaded = [] {
            require_system_delay_library(L"mfplat.dll", "MFPlat.DLL");
            return true;
        }();
        (void)loaded;
#endif
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (initialized != RPC_E_CHANGED_MODE) check_mf(initialized, "CoInitializeEx");
        owns_com_ = SUCCEEDED(initialized);
        const HRESULT started = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(started)) {
            if (owns_com_) CoUninitialize();
            check_mf(started, "MFStartup");
        }
    }
    ~MediaFoundationScope() {
        MFShutdown();
        if (owns_com_) CoUninitialize();
    }
    MediaFoundationScope(const MediaFoundationScope&) = delete;
    MediaFoundationScope& operator=(const MediaFoundationScope&) = delete;

private:
    bool owns_com_ = false;
};

struct Activations {
    IMFActivate** items = nullptr;
    UINT32 count = 0;
    ~Activations() {
        for (UINT32 i = 0; i < count; ++i) items[i]->Release();
        CoTaskMemFree(items);
    }
};

struct Transform {
    ComPtr<IMFActivate> activation;
    ComPtr<IMFTransform> mft;
    ~Transform() {
        if (activation) activation->ShutdownObject();
    }
};

struct LockedBuffer {
    IMFMediaBuffer* buffer;
    BYTE* bytes = nullptr;
    DWORD length = 0;

    explicit LockedBuffer(IMFMediaBuffer* source) : buffer(source) {
        check_mf(buffer->Lock(&bytes, nullptr, &length), "IMFMediaBuffer::Lock");
    }
    ~LockedBuffer() { buffer->Unlock(); }
};

class MfDecoder final : public VideoDecoder {
public:
    MfDecoder(VideoCodec codec, ID3D11Device* device, FrameCallback output,
              std::uint32_t width, std::uint32_t height)
        : upload_(device), output_(std::move(output)) {
        // Some decoders rely on the input frame size instead of correcting it from the first
        // frame. Only a probe, which never submits a frame, uses a representative size.
        if (!output_ && !width && !height) {
            width = 1920;
            height = 1080;
        }
        MFT_REGISTER_TYPE_INFO input_registration{MFMediaType_Video, mf_codec(codec)};
        Activations activations;
        check_mf(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
            MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
            &input_registration, nullptr, &activations.items, &activations.count), "MFTEnumEx");

        std::string failure = "No synchronous Media Foundation NV12 decoder found";
        for (UINT32 i = 0; i < activations.count; ++i) {
            auto candidate = std::make_unique<Transform>();
            candidate->activation = activations.items[i];
            if (FAILED(candidate->activation->ActivateObject(IID_PPV_ARGS(&candidate->mft)))) continue;
            ComPtr<IMFAttributes> attributes;
            UINT32 async = 0;
            if (SUCCEEDED(candidate->mft->GetAttributes(&attributes))) {
                attributes->GetUINT32(MF_TRANSFORM_ASYNC, &async);
            }
            if (async) continue;
            try {
                input_id_ = output_id_ = 0;
                const HRESULT ids = candidate->mft->GetStreamIDs(1, &input_id_, 1, &output_id_);
                if (ids != E_NOTIMPL) check_mf(ids, "IMFTransform::GetStreamIDs");
                ComPtr<IMFMediaType> input;
                check_mf(MFCreateMediaType(&input), "MFCreateMediaType");
                check_mf(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "MF_MT_MAJOR_TYPE");
                check_mf(input->SetGUID(MF_MT_SUBTYPE, mf_codec(codec)), "MF_MT_SUBTYPE");
                check_mf(MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, width, height),
                         "MF_MT_FRAME_SIZE");
                check_mf(candidate->mft->SetInputType(input_id_, input.Get(), 0), "MFT SetInputType");
                select_output(candidate->mft.Get(), width, height);
                name_ = "Media Foundation " + std::string(video_codec_name(codec));
                transform_ = std::move(candidate);
                return;
            } catch (const std::runtime_error& error) {
                failure = error.what();
            }
        }
        throw std::runtime_error(failure);
    }

    ~MfDecoder() override {
        if (streaming_) transform_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }

    void submit(std::span<const std::uint8_t> frame, std::uint64_t timestamp_us) override {
        if (frame.empty()) return;
        if (frame.size() > std::numeric_limits<DWORD>::max() ||
            timestamp_us > std::numeric_limits<LONGLONG>::max() / 10u) {
            throw std::runtime_error("Media Foundation input exceeds supported limits");
        }
        if (!streaming_) {
            check_mf(transform_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0),
                     "MFT begin streaming");
            streaming_ = true;
            check_mf(transform_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0),
                     "MFT start stream");
        }
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        check_mf(MFCreateSample(&sample), "MFCreateSample");
        check_mf(MFCreateMemoryBuffer(static_cast<DWORD>(frame.size()), &buffer), "MFCreateMemoryBuffer");
        {
            const LockedBuffer locked(buffer.Get());
            std::memcpy(locked.bytes, frame.data(), frame.size());
        }
        check_mf(buffer->SetCurrentLength(static_cast<DWORD>(frame.size())), "SetCurrentLength");
        check_mf(sample->AddBuffer(buffer.Get()), "IMFSample::AddBuffer");
        check_mf(sample->SetSampleTime(static_cast<LONGLONG>(timestamp_us) * 10), "SetSampleTime");
        auto accepted = transform_->mft->ProcessInput(input_id_, sample.Get(), 0);
        if (accepted == MF_E_NOTACCEPTING) {
            pump();
            accepted = transform_->mft->ProcessInput(input_id_, sample.Get(), 0);
        }
        check_mf(accepted, "MFT ProcessInput");
        if (timestamps_.size() == 256) timestamps_.pop_front();
        timestamps_.push_back(timestamp_us);
        pump();
    }

    void drain() override {
        if (!streaming_) return;
        check_mf(transform_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, input_id_),
                 "MFT end stream");
        check_mf(transform_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0), "MFT drain");
        pump();
    }

    const std::string& implementation_name() const noexcept override { return name_; }

private:
    void select_output(IMFTransform* mft, UINT32 width = 0, UINT32 height = 0) {
        bool configured = false;
        if (width && height) {
            ComPtr<IMFMediaType> output;
            check_mf(MFCreateMediaType(&output), "MFCreateMediaType");
            check_mf(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "MF_MT_MAJOR_TYPE");
            check_mf(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "MF_MT_SUBTYPE");
            check_mf(MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, width, height), "MF_MT_FRAME_SIZE");
            configured = SUCCEEDED(mft->SetOutputType(output_id_, output.Get(), 0));
        }
        for (DWORD index = 0; !configured; ++index) {
            ComPtr<IMFMediaType> type;
            const HRESULT available = mft->GetOutputAvailableType(output_id_, index, &type);
            if (available == MF_E_NO_MORE_TYPES) break;
            check_mf(available, "MFT GetOutputAvailableType");
            GUID subtype{};
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_NV12) continue;
            configured = SUCCEEDED(mft->SetOutputType(output_id_, type.Get(), 0));
        }
        if (!configured) throw std::runtime_error("Media Foundation decoder did not offer NV12");
        ComPtr<IMFMediaType> current;
        check_mf(mft->GetOutputCurrentType(output_id_, &current), "MFT GetOutputCurrentType");
        check_mf(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &width_, &height_),
                 "Media Foundation output dimensions");
        constexpr auto limit = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        if (!width_ || !height_ || width_ > limit || height_ > limit || (width_ & 1u) || (height_ & 1u)) {
            throw std::runtime_error("Invalid Media Foundation NV12 dimensions");
        }
        visible_width_ = width_;
        visible_height_ = height_;
        MFVideoArea aperture{};
        UINT32 aperture_size = 0;
        if (SUCCEEDED(current->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                reinterpret_cast<UINT8*>(&aperture), sizeof(aperture), &aperture_size)) &&
            aperture_size == sizeof(aperture) && aperture.OffsetX.value == 0 &&
            aperture.OffsetX.fract == 0 && aperture.OffsetY.value == 0 && aperture.OffsetY.fract == 0 &&
            aperture.Area.cx > 0 && aperture.Area.cy > 0 &&
            static_cast<UINT32>(aperture.Area.cx) <= width_ && static_cast<UINT32>(aperture.Area.cy) <= height_) {
            visible_width_ = static_cast<UINT32>(aperture.Area.cx);
            visible_height_ = static_cast<UINT32>(aperture.Area.cy);
        }
        stride_ = width_;
        UINT32 declared_stride = 0;
        if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &declared_stride))) {
            if (declared_stride < width_ || declared_stride > std::numeric_limits<LONG>::max()) {
                throw std::runtime_error("Invalid Media Foundation NV12 stride");
            }
            stride_ = declared_stride;
        }
        check_mf(mft->GetOutputStreamInfo(output_id_, &output_info_), "MFT GetOutputStreamInfo");
    }

    std::uint64_t presentation_time(IMFSample* sample) {
        LONGLONG time = -1;
        if (SUCCEEDED(sample->GetSampleTime(&time)) && time >= 0) {
            const auto timestamp = static_cast<std::uint64_t>(time / 10);
            const auto found = std::find(timestamps_.begin(), timestamps_.end(), timestamp);
            if (found != timestamps_.end()) timestamps_.erase(found);
            else if (!timestamps_.empty()) timestamps_.pop_front();
            return timestamp;
        }
        if (timestamps_.empty()) return 0;
        const auto timestamp = timestamps_.front();
        timestamps_.pop_front();
        return timestamp;
    }

    void present(IMFSample* sample) {
        const auto timestamp = presentation_time(sample);
        if (!output_) return;
        ComPtr<IMFMediaBuffer> buffer;
        check_mf(sample->ConvertToContiguousBuffer(&buffer), "IMFSample::ConvertToContiguousBuffer");
        ID3D11Texture2D* texture = nullptr;
        ComPtr<IMF2DBuffer> buffer_2d;
        if (SUCCEEDED(buffer.As(&buffer_2d))) {
            // Copy the logical image, not the native surface pitch or allocation size.
            DWORD length = 0;
            check_mf(buffer_2d->GetContiguousLength(&length), "IMF2DBuffer::GetContiguousLength");
            const std::size_t expected = static_cast<std::size_t>(width_) * (height_ + height_ / 2);
            if (length != expected) throw std::runtime_error("Unexpected Media Foundation NV12 layout");
            contiguous_.resize(length);
            check_mf(buffer_2d->ContiguousCopyTo(contiguous_.data(), length),
                     "IMF2DBuffer::ContiguousCopyTo");
            texture = upload_.upload(contiguous_, width_, width_, height_, DXGI_FORMAT_NV12);
        } else {
            const LockedBuffer locked(buffer.Get());
            texture = upload_.upload({locked.bytes, locked.length}, stride_, width_, height_, DXGI_FORMAT_NV12);
        }
        output_(texture, visible_width_, visible_height_, timestamp);
    }

    void pump() {
        unsigned stream_changes = 0;
        for (;;) {
            ComPtr<IMFSample> supplied;
            if (!(output_info_.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                          MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                ComPtr<IMFMediaBuffer> buffer;
                check_mf(MFCreateSample(&supplied), "MFCreateSample");
                DWORD capacity = 0;
                if (output_info_.cbAlignment == 0 &&
                    SUCCEEDED(MFCreate2DMediaBuffer(width_, height_, MFVideoFormat_NV12.Data1, FALSE, &buffer))) {
                    buffer->GetMaxLength(&capacity);
                    if (capacity < output_info_.cbSize) buffer.Reset();
                }
                if (!buffer) {
                    check_mf(MFCreateAlignedMemoryBuffer(output_info_.cbSize, output_info_.cbAlignment, &buffer),
                             "MFCreateAlignedMemoryBuffer");
                }
                check_mf(supplied->AddBuffer(buffer.Get()), "IMFSample::AddBuffer");
            }
            MFT_OUTPUT_DATA_BUFFER output{};
            output.dwStreamID = output_id_;
            output.pSample = supplied.Get();
            DWORD status = 0;
            const HRESULT result = transform_->mft->ProcessOutput(0, 1, &output, &status);
            ComPtr<IMFCollection> events;
            events.Attach(output.pEvents);
            ComPtr<IMFSample> provided;
            // Adopt only a returned reference, never the sample we supplied.
            if (output.pSample != supplied.Get()) provided.Attach(output.pSample);

            if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (++stream_changes > 4) throw std::runtime_error("Repeated Media Foundation format changes");
                select_output(transform_->mft.Get());
                continue;
            }
            check_mf(result, "MFT ProcessOutput");
            if ((output.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE ||
                !output.pSample) return;
            present(output.pSample);
            stream_changes = 0;
        }
    }

    MediaFoundationScope runtime_;
    VideoUpload upload_;
    FrameCallback output_;
    std::unique_ptr<Transform> transform_;
    std::string name_;
    std::vector<std::uint8_t> contiguous_;
    std::deque<std::uint64_t> timestamps_;
    MFT_OUTPUT_STREAM_INFO output_info_{};
    DWORD input_id_ = 0;
    DWORD output_id_ = 0;
    UINT32 width_ = 0;
    UINT32 height_ = 0;
    UINT32 visible_width_ = 0;
    UINT32 visible_height_ = 0;
    UINT32 stride_ = 0;
    bool streaming_ = false;
};

} // namespace

std::unique_ptr<VideoDecoder> make_mf_decoder(VideoCodec codec, ID3D11Device* device,
    VideoDecoder::FrameCallback output, std::uint32_t width, std::uint32_t height) {
    return std::make_unique<MfDecoder>(codec, device, std::move(output), width, height);
}

} // namespace remoe
