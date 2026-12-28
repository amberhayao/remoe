#include "video_window.h"

#include "resource.h"

#include <d3d10.h>
#include <imm.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <utility>

namespace remoe {
namespace {

constexpr UINT_PTR kTitleTimer = 1;
constexpr UINT kDownload = 4100;
constexpr UINT kReconnect = WM_APP + 1;
constexpr UINT kFirstFrame = WM_APP + 2;

void check_hr(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        char code[16]{};
        sprintf_s(code, "%08lX", static_cast<unsigned long>(hr));
        throw std::runtime_error(std::string(operation) + " failed, HRESULT=0x" + code);
    }
}

Microsoft::WRL::ComPtr<ID3D11Device> create_video_device(IDXGIAdapter1* adapter) {
    constexpr D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
    };
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                &device, nullptr, nullptr))) return {};
    UINT support = 0;
    if (FAILED(device->CheckFormatSupport(DXGI_FORMAT_NV12, &support)) ||
        !(support & D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT)) return {};
    return device;
}

RECT fitted_video_rectangle(std::uint32_t input_width, std::uint32_t input_height,
                            std::uint32_t output_width, std::uint32_t output_height) {
    RECT destination{0, 0, static_cast<LONG>(output_width), static_cast<LONG>(output_height)};
    if (input_width == 0 || input_height == 0 || output_width == 0 || output_height == 0) {
        return destination;
    }
    const double input_aspect = static_cast<double>(input_width) / input_height;
    const double output_aspect = static_cast<double>(output_width) / output_height;
    if (input_aspect > output_aspect) {
        const LONG fitted_height = static_cast<LONG>(output_width / input_aspect);
        destination.top = (static_cast<LONG>(output_height) - fitted_height) / 2;
        destination.bottom = destination.top + fitted_height;
    } else {
        const LONG fitted_width = static_cast<LONG>(output_height * input_aspect);
        destination.left = (static_cast<LONG>(output_width) - fitted_width) / 2;
        destination.right = destination.left + fitted_width;
    }
    return destination;
}

} // namespace

VideoWindow::VideoWindow(std::uint32_t width, std::uint32_t height, bool weak_network,
                         VideoCodec codec, ID3D11Device* device)
    : weak_network_(weak_network), codec_(codec), device_(device) {
    video_width_ = width;
    video_height_ = height;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_REMOE_ICON));
    window_class.hIconSm = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_REMOE_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    window_class.lpszClassName = L"RemoeClientWindow";
    if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        throw std::runtime_error("RegisterClassExW failed");
    }

    RECT rectangle{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    AdjustWindowRect(&rectangle, WS_OVERLAPPEDWINDOW, FALSE);
    window_ = CreateWindowExW(0, window_class.lpszClassName, L"remoe client",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              rectangle.right - rectangle.left, rectangle.bottom - rectangle.top,
                              nullptr, nullptr, instance, this);
    if (!window_) throw std::runtime_error("CreateWindowExW failed");
    if (!ImmAssociateContextEx(window_, nullptr, 0)) {
        DestroyWindow(window_);
        window_ = nullptr;
        throw std::runtime_error("failed to disable input methods for the remote window");
    }

    try {
        create_device_and_swapchain(width, height);
    } catch (...) {
        DestroyWindow(window_);
        window_ = nullptr;
        throw;
    }
    if (weak_network_) refresh_title();
    ShowWindow(window_, SW_SHOWMAXIMIZED);
    UpdateWindow(window_);
    SetTimer(window_, kTitleTimer, 1000, nullptr);
}

VideoWindow::~VideoWindow() {
    running_ = false;
    if (frame_latency_waitable_) {
        CloseHandle(frame_latency_waitable_);
        frame_latency_waitable_ = nullptr;
    }
    if (window_ && IsWindow(window_)) DestroyWindow(window_);
}

Microsoft::WRL::ComPtr<ID3D11Device> VideoWindow::create_render_device() {
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    // Keep the Intel path for oneVPL where possible. CPU-backed NVDEC/MFT output
    // can also be uploaded on a non-Intel rendering adapter.
    for (const bool intel : {true, false}) {
        for (UINT index = 0;; ++index) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            const HRESULT result = factory->EnumAdapters1(index, &adapter);
            if (result == DXGI_ERROR_NOT_FOUND) break;
            check_hr(result, "IDXGIFactory2::EnumAdapters1");
            DXGI_ADAPTER_DESC1 description{};
            check_hr(adapter->GetDesc1(&description), "IDXGIAdapter1::GetDesc1");
            if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
                ((description.VendorId == 0x8086) != intel)) continue;
            if (auto device = create_video_device(adapter.Get())) return device;
        }
    }
    throw VideoAdapterNotFound();
}

void VideoWindow::create_device_and_swapchain(std::uint32_t width, std::uint32_t height) {
    if (!device_) device_ = create_render_device();
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    check_hr(device_.As(&dxgi_device), "Query IDXGIDevice");
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    check_hr(dxgi_device->GetAdapter(&adapter), "IDXGIDevice::GetAdapter");
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    check_hr(adapter->GetParent(IID_PPV_ARGS(&factory)), "IDXGIAdapter::GetParent");
    device_->GetImmediateContext(&context_);

    Microsoft::WRL::ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(context_.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
    check_hr(device_.As(&video_device_), "Query ID3D11VideoDevice");
    check_hr(context_.As(&video_context_), "Query ID3D11VideoContext");

    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = (std::max)(width, 1u);
    description.Height = (std::max)(height, 1u);
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    check_hr(factory->CreateSwapChainForHwnd(device_.Get(), window_, &description, nullptr,
                                              nullptr, &swapchain_),
             "CreateSwapChainForHwnd");
    factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);
    swapchain_width_ = description.Width;
    swapchain_height_ = description.Height;

    Microsoft::WRL::ComPtr<IDXGISwapChain2> swapchain2;
    check_hr(swapchain_.As(&swapchain2), "Query IDXGISwapChain2");
    check_hr(swapchain2->SetMaximumFrameLatency(1),
             "IDXGISwapChain2::SetMaximumFrameLatency");
    frame_latency_waitable_ = swapchain2->GetFrameLatencyWaitableObject();
    if (!frame_latency_waitable_) {
        throw std::runtime_error("GetFrameLatencyWaitableObject returned a null handle");
    }
}

void VideoWindow::resize_swapchain(std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0 ||
        (width == swapchain_width_ && height == swapchain_height_)) return;
    output_view_.Reset();
    video_processor_.Reset();
    video_enumerator_.Reset();
    context_->Flush();
    check_hr(swapchain_->ResizeBuffers(
                 0, width, height, DXGI_FORMAT_UNKNOWN,
                 DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT),
             "IDXGISwapChain::ResizeBuffers");
    swapchain_width_ = width;
    swapchain_height_ = height;
}

void VideoWindow::ensure_video_processor(std::uint32_t input_width, std::uint32_t input_height,
                                         std::uint32_t output_width, std::uint32_t output_height) {
    if (video_processor_ && input_width == processor_input_width_ &&
        input_height == processor_input_height_ && output_width == processor_output_width_ &&
        output_height == processor_output_height_) return;

    output_view_.Reset();
    video_processor_.Reset();
    video_enumerator_.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC description{};
    description.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    description.InputFrameRate = {60, 1};
    description.InputWidth = input_width;
    description.InputHeight = input_height;
    description.OutputFrameRate = {60, 1};
    description.OutputWidth = output_width;
    description.OutputHeight = output_height;
    description.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    check_hr(video_device_->CreateVideoProcessorEnumerator(&description, &video_enumerator_),
             "CreateVideoProcessorEnumerator");
    check_hr(video_device_->CreateVideoProcessor(video_enumerator_.Get(), 0, &video_processor_),
             "CreateVideoProcessor");

    Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
    check_hr(swapchain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer)), "IDXGISwapChain::GetBuffer");
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_description{};
    output_description.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    check_hr(video_device_->CreateVideoProcessorOutputView(back_buffer.Get(), video_enumerator_.Get(),
                                                            &output_description, &output_view_),
             "CreateVideoProcessorOutputView");
    processor_input_width_ = input_width;
    processor_input_height_ = input_height;
    processor_output_width_ = output_width;
    processor_output_height_ = output_height;
}

bool VideoWindow::present(ID3D11Texture2D* texture, std::uint32_t width, std::uint32_t height) {
    if (!running_ || !texture) return false;
    RECT client{};
    if (!GetClientRect(window_, &client)) return false;
    const auto output_width = static_cast<std::uint32_t>((std::max)(client.right - client.left, 0L));
    const auto output_height = static_cast<std::uint32_t>((std::max)(client.bottom - client.top, 0L));
    // Do not consume a readiness signal when there is nothing to present to.
    if (output_width == 0 || output_height == 0 || IsIconic(window_)) return false;
    if (!presentation_gate_.ready()) {
        const DWORD wait_result = WaitForSingleObject(frame_latency_waitable_, 1);
        if (wait_result == WAIT_FAILED) {
            throw std::runtime_error("frame-latency wait failed, error=" +
                                     std::to_string(GetLastError()));
        }
        if (!presentation_gate_.acquire(wait_result == WAIT_OBJECT_0)) return false;
    }

    resize_swapchain(output_width, output_height);
    ensure_video_processor(width, height, output_width, output_height);
    video_width_ = width;
    video_height_ = height;

    D3D11_TEXTURE2D_DESC texture_description{};
    texture->GetDesc(&texture_description);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_description{};
    input_description.FourCC = 0;
    input_description.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    input_description.Texture2D.MipSlice = 0;
    input_description.Texture2D.ArraySlice = 0;

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> input_view;
    check_hr(video_device_->CreateVideoProcessorInputView(texture, video_enumerator_.Get(),
                                                           &input_description, &input_view),
             "CreateVideoProcessorInputView");

    RECT destination = fitted_video_rectangle(width, height, output_width, output_height);
    RECT source{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    video_context_->VideoProcessorSetStreamSourceRect(video_processor_.Get(), 0, TRUE, &source);
    video_context_->VideoProcessorSetStreamDestRect(video_processor_.Get(), 0, TRUE, &destination);
    D3D11_VIDEO_COLOR background{};
    video_context_->VideoProcessorSetOutputBackgroundColor(video_processor_.Get(), FALSE,
                                                            &background);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    check_hr(video_context_->VideoProcessorBlt(video_processor_.Get(), output_view_.Get(), 0, 1,
                                                &stream),
             "VideoProcessorBlt");
    // The waitable object keeps one VSync-paced frame in flight. DO_NOT_WAIT is
    // a final guard against DXGI turning a transiently busy queue into latency.
    const HRESULT result = swapchain_->Present(1, DXGI_PRESENT_DO_NOT_WAIT);
    // A busy or occluded Present has not displayed a frame. Retain readiness
    // so the next decoded frame can retry without waiting for another signal.
    presentation_gate_.completed(result == S_OK);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING || result == DXGI_STATUS_OCCLUDED) return false;
    check_hr(result, "IDXGISwapChain::Present");
    return result == S_OK;
}

int VideoWindow::message_loop() {
    MSG message{};
    int exit_code = 0;
    loop_exit_reason_ = "window closed/stopped";
    while (running_) {
        const int result = GetMessageW(&message, nullptr, 0, 0);
        if (result == 0) {
            loop_exit_reason_ = "thread WM_QUIT";
            exit_code = static_cast<int>(message.wParam);
            break;
        }
        if (result < 0) {
            loop_exit_reason_ = "GetMessageW failed";
            exit_code = 1;
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    running_ = false;
    return exit_code;
}

void VideoWindow::request_close() noexcept {
    // Let the owner thread consume WM_CLOSE and destroy this window before the
    // session loop ends. Pre-clearing running_ skips pumping that close message.
    if (window_) PostMessageW(window_, WM_CLOSE, 0, 0);
}

void VideoWindow::request_reconnect() noexcept {
    if (running_) PostMessageW(window_, kReconnect, 0, 0);
}

void VideoWindow::notify_first_frame() noexcept {
    if (running_) PostMessageW(window_, kFirstFrame, 0, 0);
}

void VideoWindow::detach_session() noexcept {
    input_callback_ = {};
    download_callback_ = {};
    pressed_keys_.clear();
    pressed_buttons_.clear();
    if (GetCapture() == window_) ReleaseCapture();
}

bool VideoWindow::wait_for_reconnect(DWORD milliseconds) {
    const auto deadline = GetTickCount64() + milliseconds;
    while (reconnect_requested_) {
        MSG msg{};
        while (reconnect_requested_ && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                reconnect_requested_ = false;
                return false;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        const auto now = GetTickCount64();
        if (!reconnect_requested_ || now >= deadline) break;
        if (MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now),
                                        QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            throw std::runtime_error("Failed to process messages during reconnect");
    }
    return reconnect_requested_;
}

void VideoWindow::resume_playback(VideoCodec codec) {
    codec_ = codec;
    reconnect_requested_ = false;
    waiting_for_frame_ = true;
    input_sequence_ = 0;
    update_transfer_statistics(0, 0);
    update_frame_age(0);
    running_ = true;
    SetWindowTextW(window_, L"remoe client | 已重新连接，等待画面…");
}

void VideoWindow::set_input_callback(
    std::function<bool(const protocol::InputEvent&)> callback) {
    input_callback_ = std::move(callback);
}

bool VideoWindow::send_input(protocol::InputEvent event) {
    if (!input_callback_ || !running_) return false;
    event.sequence = input_sequence_++;
    if (input_callback_(event)) return true;
    request_close();
    return false;
}

bool VideoWindow::send_mouse_move(LONG x, LONG y) {
    RECT client{};
    if (!GetClientRect(window_, &client)) return false;
    const LONG client_width = client.right - client.left;
    const LONG client_height = client.bottom - client.top;
    RECT video = fitted_video_rectangle(video_width_, video_height_,
                                        static_cast<std::uint32_t>((std::max)(client_width, 0L)),
                                        static_cast<std::uint32_t>((std::max)(client_height, 0L)));
    if (video.right - video.left <= 1 || video.bottom - video.top <= 1) return false;
    if (pressed_buttons_.empty() &&
        (x < video.left || x >= video.right || y < video.top || y >= video.bottom)) return false;
    x = (std::clamp)(x, video.left, video.right - 1);
    y = (std::clamp)(y, video.top, video.bottom - 1);
    protocol::InputEvent event;
    event.type = protocol::InputType::MouseMove;
    event.value1 = static_cast<std::int32_t>(
        static_cast<std::int64_t>(x - video.left) * 65535 / (video.right - video.left - 1));
    event.value2 = static_cast<std::int32_t>(
        static_cast<std::int64_t>(y - video.top) * 65535 / (video.bottom - video.top - 1));
    return send_input(event);
}

void VideoWindow::send_mouse_button(protocol::InputType type, bool release) {
    protocol::InputEvent event;
    event.type = type;
    if (release) {
        event.flags = protocol::kInputRelease;
        pressed_buttons_.erase(type);
    } else {
        pressed_buttons_.insert(type);
    }
    send_input(event);
}

void VideoWindow::send_keyboard(LPARAM key_data, bool release) {
    const std::uint32_t scan_code = (static_cast<std::uint32_t>(key_data) >> 16) & 0xFFu;
    if (scan_code == 0) return;
    const bool extended = (static_cast<std::uint32_t>(key_data) & (1u << 24)) != 0;
    const std::uint32_t key = scan_code | (extended ? 0x10000u : 0u);
    protocol::InputEvent event;
    event.type = protocol::InputType::Keyboard;
    event.value1 = static_cast<std::int32_t>(scan_code);
    if (extended) event.flags |= protocol::kInputExtendedKey;
    if (release) {
        event.flags |= protocol::kInputRelease;
        pressed_keys_.erase(key);
    } else {
        pressed_keys_.insert(key);
    }
    send_input(event);
}

void VideoWindow::release_local_inputs() {
    const auto keys = pressed_keys_;
    for (std::uint32_t key : keys) {
        protocol::InputEvent event;
        event.type = protocol::InputType::Keyboard;
        event.flags = protocol::kInputRelease;
        event.value1 = static_cast<std::int32_t>(key & 0xFFFFu);
        if (key & 0x10000u) event.flags |= protocol::kInputExtendedKey;
        send_input(event);
    }
    const auto buttons = pressed_buttons_;
    for (auto button : buttons) send_mouse_button(button, true);
    pressed_keys_.clear();
    pressed_buttons_.clear();
    ReleaseCapture();
}

void VideoWindow::update_transfer_statistics(double video_mbps,
                                             double network_mb_per_second) noexcept {
    video_mbps_ = video_mbps;
    network_mb_per_second_ = network_mb_per_second;
}

void VideoWindow::set_download_callback(std::function<std::wstring(HWND, bool)> callback) {
    if (GetMenu(window_)) {
        download_callback_ = std::move(callback);
        return;
    }
    const HMENU menu = CreateMenu();
    if (!menu || !AppendMenuW(menu, MF_STRING, kDownload, L"从服务端下载文件…") || !SetMenu(window_, menu)) {
        if (menu) DestroyMenu(menu);
        throw std::runtime_error("Failed to create file download menu");
    }
    download_callback_ = std::move(callback);
    DrawMenuBar(window_);
}

void VideoWindow::refresh_download(bool clicked) {
    if (!download_callback_ || !running_ || waiting_for_frame_) return;
    if (clicked) release_local_inputs();
    auto label = download_callback_(window_, clicked);
    if (running_ && label != download_label_) {
        download_label_ = std::move(label);
        ModifyMenuW(GetMenu(window_), kDownload, MF_BYCOMMAND | MF_STRING, kDownload, download_label_.c_str());
        DrawMenuBar(window_);
    }
}

void VideoWindow::refresh_title() noexcept {
    if (!running_ || !window_ || waiting_for_frame_) return;
    const wchar_t* codec = codec_ == VideoCodec::H265 ? L"H.265" : codec_ == VideoCodec::H264 ? L"H.264" : L"AV1";
    wchar_t mode[144]{};
    if (weak_network_) {
        const auto target_bps = host_target_bps_.load();
        if (!rtp_received_) {
            swprintf_s(mode, L" | Weak network: waiting for %ls RTP (try Low latency if unavailable)", codec);
        } else if (!target_bps) {
            swprintf_s(mode, L" | %ls RTP: no Host rate report (adaptation unconfirmed)", codec);
        } else {
            swprintf_s(mode, L" | %ls RTP: last Host target %.2f Mbps%ls", codec, target_bps / 1'000'000.0,
                       host_target_changed_ ? L"" : L" (adaptation unconfirmed)");
        }
    }
    wchar_t encode[48]{};
    if (const auto us = host_encode_time_us_.load())
        swprintf_s(encode, L" | Host encode %.2f ms", us / 1000.0);
    wchar_t title[320]{};
    swprintf_s(title, L"remoe client%ls | %ls%ls %.2f Mbps | Network %.2f MB/s | Age +%.1f ms%ls",
               mode, weak_network_ ? L"Received " : L"", codec, video_mbps_.load(),
               network_mb_per_second_.load(), frame_age_ms_.load(), encode);
    SetWindowTextW(window_, title);
}

void VideoWindow::update_frame_age(double age_ms) noexcept {
    frame_age_ms_ = (std::max)(age_ms, 0.0);
}

void VideoWindow::update_host_encode_time(std::uint32_t encode_time_us) noexcept {
    host_encode_time_us_ = encode_time_us;
}

void VideoWindow::update_weak_network_status(bool rtp_received, std::uint32_t host_target_bps,
                                            bool target_changed) noexcept {
    host_target_bps_ = host_target_bps;
    host_target_changed_ = target_changed;
    rtp_received_ = rtp_received;
}

LRESULT CALLBACK VideoWindow::window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    VideoWindow* self = reinterpret_cast<VideoWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<VideoWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (message == WM_CLOSE) {
        if (self) self->release_local_inputs();
        if (self) self->running_ = false;
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        if (self) {
            self->running_ = false;
            self->reconnect_requested_ = false;
        }
        // This is one playback session, not the owner thread/process lifetime.
        // MSVC std::async can reuse this thread: a queued WM_QUIT would instantly
        // terminate the next session after it successfully received its header.
        // A synchronous WM_CLOSE may run *inside* GetMessage without producing
        // a queued MSG. Wake that GetMessage so it can observe running_=false.
        // Unlike WM_QUIT, a leftover WM_NULL is harmless to a reused thread.
        PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (self) {
        if (message == kReconnect && self->running_) {
            self->running_ = false;
            self->reconnect_requested_ = true;
            self->loop_exit_reason_ = "direct transport lost";
            SetWindowTextW(window, L"remoe client | 连接中断，正在重连…");
            if (const auto menu = GetMenu(window)) {
                ModifyMenuW(menu, kDownload, MF_BYCOMMAND | MF_STRING | MF_GRAYED, kDownload, L"正在重连…");
                self->download_label_.clear();
                DrawMenuBar(window);
            }
            return 0;
        }
        if (message == kFirstFrame && self->running_ && self->waiting_for_frame_) {
            self->waiting_for_frame_ = false;
            self->refresh_title();
            self->refresh_download(false);
            return 0;
        }
        if (!self->running_ || self->waiting_for_frame_ ||
            static_cast<std::uintptr_t>(GetMessageExtraInfo()) ==
            protocol::kInjectedInputMarker) {
            switch (message) {
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
            case WM_XBUTTONDOWN:
            case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
            case WM_XBUTTONUP:
            case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            case WM_KEYDOWN: case WM_SYSKEYDOWN:
            case WM_KEYUP: case WM_SYSKEYUP:
                return 0;
            default:
                break;
            }
        }
        switch (message) {
        case WM_COMMAND:
            if (LOWORD(wparam) == kDownload && !lparam) {
                self->refresh_download(true);
                return 0;
            }
            break;
        case WM_TIMER:
            if (wparam == kTitleTimer) {
                self->refresh_title();
                self->refresh_download(false);
            }
            return 0;
        case WM_MOUSEMOVE:
            self->send_mouse_move(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN: {
            if (!self->send_mouse_move(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam))) return 0;
            SetFocus(window);
            SetCapture(window);
            protocol::InputType type = protocol::InputType::MouseLeft;
            if (message == WM_RBUTTONDOWN) type = protocol::InputType::MouseRight;
            else if (message == WM_MBUTTONDOWN) type = protocol::InputType::MouseMiddle;
            else if (message == WM_XBUTTONDOWN) {
                type = GET_XBUTTON_WPARAM(wparam) == XBUTTON1
                    ? protocol::InputType::MouseX1 : protocol::InputType::MouseX2;
            }
            self->send_mouse_button(type, false);
            return TRUE;
        }
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        case WM_XBUTTONUP: {
            protocol::InputType type = protocol::InputType::MouseLeft;
            if (message == WM_RBUTTONUP) type = protocol::InputType::MouseRight;
            else if (message == WM_MBUTTONUP) type = protocol::InputType::MouseMiddle;
            else if (message == WM_XBUTTONUP) {
                type = GET_XBUTTON_WPARAM(wparam) == XBUTTON1
                    ? protocol::InputType::MouseX1 : protocol::InputType::MouseX2;
            }
            self->send_mouse_button(type, true);
            if (self->pressed_buttons_.empty()) ReleaseCapture();
            return TRUE;
        }
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
            protocol::InputEvent event;
            event.type = message == WM_MOUSEWHEEL ? protocol::InputType::MouseWheel
                                                  : protocol::InputType::MouseHorizontalWheel;
            event.value1 = GET_WHEEL_DELTA_WPARAM(wparam);
            self->send_input(event);
            return 0;
        }
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            self->send_keyboard(lparam, false);
            return 0;
        case WM_KEYUP: case WM_SYSKEYUP:
            self->send_keyboard(lparam, true);
            return 0;
        case WM_KILLFOCUS:
            self->release_local_inputs();
            return 0;
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace remoe
