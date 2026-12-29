#include "desktop_capture.h"
#include "physical_display.h"

#include <cstdio>
#include <stdexcept>
#include <string>

namespace remoe {
namespace {

class CaptureOperationError : public std::runtime_error {
public:
    CaptureOperationError(const std::string& message, HRESULT hr)
        : std::runtime_error(message), result(hr) {}
    const HRESULT result;
};

void check_hr(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        throw CaptureOperationError(std::string(operation) + " failed, HRESULT=0x" +
                                 [] (HRESULT value) {
                                     char text[16]{};
                                     sprintf_s(text, "%08lX", static_cast<unsigned long>(value));
                                     return std::string(text);
                                 }(hr), hr);
    }
}

} // namespace

DesktopCapture::DesktopCapture(std::uint32_t output_index, std::wstring monitor_path,
                               std::wstring virtual_instance, DesktopPolicy desktop_policy)
    : output_index_(output_index), physical_monitor_path_(std::move(monitor_path)),
      virtual_instance_(std::move(virtual_instance)), desktop_policy_(desktop_policy) {
    initialize_device();
    create_duplication();
}

void DesktopCapture::initialize_device() {
    duplication_.Reset();
    video_processor_.Reset();
    video_enumerator_.Reset();
    video_context_.Reset();
    video_device_.Reset();
    context_.Reset();
    device_.Reset();
    output_.Reset();
    adapter_.Reset();
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

    const auto physical_source = display_detail::resolve_capture_source(physical_monitor_path_, virtual_instance_);
    std::uint32_t remaining = output_index_;
    for (UINT adapter_index = 0;; ++adapter_index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        const HRESULT adapter_result = factory->EnumAdapters1(adapter_index, &adapter);
        if (adapter_result == DXGI_ERROR_NOT_FOUND) break;
        check_hr(adapter_result, "IDXGIFactory1::EnumAdapters1 during capture initialization");

        for (UINT local_output = 0;; ++local_output) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            const HRESULT output_result = adapter->EnumOutputs(local_output, &output);
            if (output_result == DXGI_ERROR_NOT_FOUND) break;
            check_hr(output_result, "IDXGIAdapter::EnumOutputs during capture initialization");
            if (!physical_source.empty()) {
                DXGI_OUTPUT_DESC description{};
                check_hr(output->GetDesc(&description), "IDXGIOutput::GetDesc while selecting physical display");
                if (!description.AttachedToDesktop ||
                    !display_detail::same_display_name(description.DeviceName, physical_source.c_str())) continue;
            } else if (remaining != 0) {
                --remaining;
                continue;
            }
            adapter_ = adapter;
            check_hr(output.As(&output_), "Query IDXGIOutput1");
            break;
        }
        if (output_) break;
    }
    if (!output_) throw std::runtime_error(physical_source.empty() ? "display output index is out of range" :
                                                                     "selected physical display has no attached DXGI output");

    D3D_FEATURE_LEVEL feature_level{};
    check_hr(D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                               nullptr, 0,
                               D3D11_SDK_VERSION, &device_, &feature_level, &context_),
             "D3D11CreateDevice");
    check_hr(device_.As(&video_device_), "Query ID3D11VideoDevice");
    check_hr(context_.As(&video_context_), "Query ID3D11VideoContext");

    DXGI_OUTPUT_DESC output_desc{};
    check_hr(output_->GetDesc(&output_desc), "IDXGIOutput::GetDesc");
    if (output_desc.DesktopCoordinates.right <= output_desc.DesktopCoordinates.left ||
        output_desc.DesktopCoordinates.bottom <= output_desc.DesktopCoordinates.top) {
        throw std::runtime_error("selected display temporarily has no desktop area");
    }
    bound_source_name_ = output_desc.DeviceName;
    left_ = output_desc.DesktopCoordinates.left;
    top_ = output_desc.DesktopCoordinates.top;
    width_ = static_cast<std::uint32_t>(output_desc.DesktopCoordinates.right - output_desc.DesktopCoordinates.left);
    height_ = static_cast<std::uint32_t>(output_desc.DesktopCoordinates.bottom - output_desc.DesktopCoordinates.top);
}

std::wstring DesktopCapture::source_name() const {
    DXGI_OUTPUT_DESC description{};
    if (!output_ || FAILED(output_->GetDesc(&description))) return {};
    return description.DeviceName;
}

void DesktopCapture::reset_device() {
    desktop_thread_.run([&](InputDesktopThread::State state) {
        initialize_device();
        desktop_generation_ = state.generation;
        recovered_ = true;
    });
}

void DesktopCapture::release_duplication() {
    desktop_thread_.run([&](InputDesktopThread::State) { duplication_.Reset(); });
}

std::unique_ptr<DesktopCapture> DesktopCapture::reopen_same_output() {
    release_duplication();
    auto staged = std::make_unique<DesktopCapture>(output_index_, physical_monitor_path_, virtual_instance_, desktop_policy_);
    if (!display_detail::same_display_name(staged->bound_source_name_.c_str(), bound_source_name_.c_str()) ||
        staged->width_ != width_ || staged->height_ != height_ || staged->left_ != left_ || staged->top_ != top_) {
        throw std::runtime_error("desktop output changed during encoder recovery");
    }
    return staged;
}

void DesktopCapture::use_device(ID3D11Device* device) {
    if (!device) throw std::runtime_error("cannot capture with a null D3D11 device");
    if (device == device_.Get()) return;

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    check_hr(device->QueryInterface(IID_PPV_ARGS(&dxgi_device)), "Query IDXGIDevice");
    Microsoft::WRL::ComPtr<IDXGIAdapter> device_adapter;
    check_hr(dxgi_device->GetAdapter(&device_adapter), "IDXGIDevice::GetAdapter");
    DXGI_ADAPTER_DESC device_description{};
    DXGI_ADAPTER_DESC1 capture_description{};
    check_hr(device_adapter->GetDesc(&device_description), "IDXGIAdapter::GetDesc");
    check_hr(adapter_->GetDesc1(&capture_description), "IDXGIAdapter1::GetDesc1");
    if (device_description.AdapterLuid.HighPart != capture_description.AdapterLuid.HighPart ||
        device_description.AdapterLuid.LowPart != capture_description.AdapterLuid.LowPart) {
        throw std::runtime_error("encoder D3D11 device belongs to a different display adapter");
    }

    duplication_.Reset();
    video_processor_.Reset();
    video_enumerator_.Reset();
    video_context_.Reset();
    video_device_.Reset();
    context_.Reset();
    device_ = device;
    device_->GetImmediateContext(&context_);
    if (!context_) throw std::runtime_error("ID3D11Device::GetImmediateContext failed");
    check_hr(device_.As(&video_device_), "Query ID3D11VideoDevice");
    check_hr(context_.As(&video_context_), "Query ID3D11VideoContext");
    scaler_source_width_ = 0;
    scaler_source_height_ = 0;
    scaler_destination_width_ = 0;
    scaler_destination_height_ = 0;
    scaler_source_format_ = DXGI_FORMAT_UNKNOWN;
    scaler_destination_format_ = DXGI_FORMAT_UNKNOWN;
    create_duplication();
}

void DesktopCapture::create_duplication() {
    desktop_thread_.run([&](InputDesktopThread::State state) {
        desktop_generation_ = state.generation;
        if (!state.available || (desktop_policy_ == DesktopPolicy::DefaultOnly && !state.default_desktop)) {
            duplication_.Reset();
            return;
        }
        const HRESULT hr = try_create_duplication();
        if (!capture_detail::is_retryable_duplication_error(hr)) {
            check_hr(hr, "IDXGIOutput1::DuplicateOutput");
        }
    });
}

void DesktopCapture::copy_frame(ID3D11Texture2D* source, ID3D11Texture2D* destination) {
    D3D11_TEXTURE2D_DESC from{}, to{};
    source->GetDesc(&from);
    destination->GetDesc(&to);
    if (from.Width == to.Width && from.Height == to.Height && from.Format == to.Format) {
        context_->CopyResource(destination, source);
    } else {
        scale_texture(source, destination, from.Width, from.Height, to.Width, to.Height,
                      from.Format, to.Format);
    }
}

HRESULT DesktopCapture::try_create_duplication() {
    duplication_.Reset();
    if (!physical_monitor_path_.empty()) {
        std::wstring current_source;
        try {
            current_source = display_detail::resolve_capture_source(physical_monitor_path_, virtual_instance_);
        } catch (const std::runtime_error&) {
            // A missing target or unsettled topology is not permission to fall
            // back to an output index (which may now point at another panel).
            return DXGI_ERROR_ACCESS_LOST;
        }
        DXGI_OUTPUT_DESC description{};
        check_hr(output_->GetDesc(&description), "IDXGIOutput::GetDesc while reopening selected display");
        const RECT& rect = description.DesktopCoordinates;
        if (!description.AttachedToDesktop ||
            !display_detail::same_display_name(description.DeviceName, current_source.c_str()) ||
            rect.left != left_ || rect.top != top_ ||
            rect.right - rect.left != static_cast<LONG>(width_) ||
            rect.bottom - rect.top != static_cast<LONG>(height_)) {
            // Refresh the bound output and input geometry on the existing
            // media rebuild path, which resolves the same monitor path.
            throw std::runtime_error("selected display changed DXGI output or geometry");
        }
    }
    const HRESULT hr = output_->DuplicateOutput(device_.Get(), &duplication_);
    if (SUCCEEDED(hr)) recovered_ = true;
    return hr;
}

CaptureResult DesktopCapture::acquire_frame(ID3D11Texture2D* destination, std::uint32_t content_width,
                                           std::uint32_t content_height, std::chrono::milliseconds timeout) {
    return acquire_frame_impl(destination, content_width, content_height, timeout,
                              capture_detail::DuplicationMode::Host);
}

CaptureResult DesktopCapture::acquire_frame_impl(ID3D11Texture2D* destination, std::uint32_t content_width,
                                                std::uint32_t content_height, std::chrono::milliseconds timeout,
                                                capture_detail::DuplicationMode mode) {
    CaptureResult result = CaptureResult::Unavailable;
    desktop_thread_.run([&](InputDesktopThread::State state) {
        check_hr(device_->GetDeviceRemovedReason(), "D3D11 device removed during desktop transition");
        const bool changed = desktop_generation_ != state.generation;
        const bool local_only = desktop_policy_ == DesktopPolicy::DefaultOnly;
        if (changed || !state.available || (local_only && !state.default_desktop)) {
            duplication_.Reset();
            video_processor_.Reset();
            video_enumerator_.Reset();
            desktop_generation_ = state.generation;
        }
        if (state.available && (!local_only || (state.default_desktop && !changed))) {
            result = acquire_on_desktop(destination, content_width, content_height, timeout, mode);
        }
    });
    return result;
}

CaptureResult DesktopCapture::acquire_on_desktop(ID3D11Texture2D* destination, std::uint32_t content_width,
                                                 std::uint32_t content_height, std::chrono::milliseconds timeout,
                                                 capture_detail::DuplicationMode mode) {
    if (!duplication_) {
        const HRESULT recreate = try_create_duplication();
        if (capture_detail::is_retryable_duplication_creation_error(recreate, mode)) return CaptureResult::Unavailable;
        check_hr(recreate, "IDXGIOutput1::DuplicateOutput after desktop switch");
    }

    DXGI_OUTDUPL_FRAME_INFO frame_info{};
    Microsoft::WRL::ComPtr<IDXGIResource> resource;
    const HRESULT hr = duplication_->AcquireNextFrame(static_cast<UINT>(timeout.count()), &frame_info, &resource);
    switch (capture_detail::classify_duplication_acquire(hr)) {
    case capture_detail::DuplicationAcquire::Timeout:
        return CaptureResult::NoFrame;
    case capture_detail::DuplicationAcquire::RetryDuplication:
        // A UAC prompt switches the visible input desktop to Winsta0\Winlogon.
        // Keep the Host alive and recreate duplication on a later frame. A
        // LocalSystem service worker can recreate against the secure desktop;
        // an ordinary user process resumes after Windows returns to Default.
        duplication_.Reset();
        return CaptureResult::Unavailable;
    case capture_detail::DuplicationAcquire::Failed:
        check_hr(hr, "AcquireNextFrame");
        break;
    case capture_detail::DuplicationAcquire::Frame:
        break;
    }

    capture_detail::DuplicationFrameRelease guard{duplication_};

    Microsoft::WRL::ComPtr<ID3D11Texture2D> source;
    HRESULT texture_result = resource ? resource.As(&source) : E_POINTER;
    if (SUCCEEDED(texture_result) && !source) texture_result = E_POINTER;
    const bool host_capture = mode == capture_detail::DuplicationMode::Host;
    if (host_capture && (texture_result == E_NOINTERFACE || texture_result == E_POINTER)) {
        return CaptureResult::InvalidFrame;
    }
    check_hr(texture_result, "Query captured ID3D11Texture2D");
    D3D11_TEXTURE2D_DESC source_description{};
    D3D11_TEXTURE2D_DESC destination_description{};
    source->GetDesc(&source_description);
    destination->GetDesc(&destination_description);
    if (host_capture && (source_description.Width == 0 || source_description.Height == 0)) {
        return CaptureResult::InvalidFrame;
    }
    if (source_description.Width == content_width &&
        source_description.Height == content_height &&
        destination_description.Width == content_width &&
        destination_description.Height == content_height &&
        source_description.Format == destination_description.Format) {
        context_->CopyResource(destination, source.Get());
    } else {
        try {
            scale_texture(source.Get(), destination, source_description.Width, source_description.Height,
                          content_width, content_height, source_description.Format,
                          destination_description.Format);
        } catch (const CaptureOperationError& error) {
            if (!capture_detail::is_invalid_frame_processing_error(error.result, mode)) throw;
            check_hr(device_->GetDeviceRemovedReason(), "D3D11 device removed while scaling capture");
            // A changing desktop can invalidate the configured video views.
            video_processor_.Reset();
            video_enumerator_.Reset();
            return CaptureResult::InvalidFrame;
        }
    }
    return CaptureResult::Frame;
}

void DesktopCapture::scale_texture(ID3D11Texture2D* source, ID3D11Texture2D* destination,
                                   std::uint32_t source_width, std::uint32_t source_height,
                                   std::uint32_t destination_width,
                                   std::uint32_t destination_height,
                                   DXGI_FORMAT source_format,
                                   DXGI_FORMAT destination_format) {
    if (!video_processor_ || source_width != scaler_source_width_ ||
        source_height != scaler_source_height_ ||
        destination_width != scaler_destination_width_ ||
        destination_height != scaler_destination_height_ ||
        source_format != scaler_source_format_ ||
        destination_format != scaler_destination_format_) {
        video_processor_.Reset();
        video_enumerator_.Reset();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC description{};
        description.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        description.InputFrameRate = {60, 1};
        description.InputWidth = source_width;
        description.InputHeight = source_height;
        description.OutputFrameRate = {60, 1};
        description.OutputWidth = destination_width;
        description.OutputHeight = destination_height;
        description.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        check_hr(video_device_->CreateVideoProcessorEnumerator(&description, &video_enumerator_),
                 "CreateVideoProcessorEnumerator(capture scaler)");
        check_hr(video_device_->CreateVideoProcessor(video_enumerator_.Get(), 0, &video_processor_),
                 "CreateVideoProcessor(capture scaler)");
        scaler_source_width_ = source_width;
        scaler_source_height_ = source_height;
        scaler_destination_width_ = destination_width;
        scaler_destination_height_ = destination_height;
        scaler_source_format_ = source_format;
        scaler_destination_format_ = destination_format;
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_description{};
    input_description.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> input_view;
    check_hr(video_device_->CreateVideoProcessorInputView(source, video_enumerator_.Get(),
                                                           &input_description, &input_view),
             "CreateVideoProcessorInputView(capture scaler)");

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_description{};
    output_description.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_view;
    check_hr(video_device_->CreateVideoProcessorOutputView(destination, video_enumerator_.Get(),
                                                            &output_description, &output_view),
             "CreateVideoProcessorOutputView(capture scaler)");

    RECT source_rectangle{0, 0, static_cast<LONG>(source_width), static_cast<LONG>(source_height)};
    RECT destination_rectangle{0, 0, static_cast<LONG>(destination_width),
                               static_cast<LONG>(destination_height)};
    video_context_->VideoProcessorSetStreamSourceRect(video_processor_.Get(), 0, TRUE,
                                                       &source_rectangle);
    video_context_->VideoProcessorSetStreamDestRect(video_processor_.Get(), 0, TRUE,
                                                     &destination_rectangle);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    check_hr(video_context_->VideoProcessorBlt(video_processor_.Get(), output_view.Get(), 0, 1,
                                                &stream),
             "VideoProcessorBlt(capture scaler)");
}

} // namespace remoe
