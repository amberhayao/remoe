#include "windows_audio.h"
#include "audio_jitter_buffer.h"
#include "opus_audio.h"
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace remoe {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::uint64_t kFrameUs = 20000;
constexpr std::size_t kFrameSize = kAudioFrameSamples * kAudioChannels;

void check_wasapi(HRESULT result) {
    if (FAILED(result))
        throw std::runtime_error("WASAPI HRESULT=" + std::to_string(static_cast<unsigned long>(result)));
}

struct ComApartment {
    ComApartment() { check_wasapi(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComApartment() { CoUninitialize(); }
};

struct RenderLoopback {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    UINT32 capacity = 0;
    bool started = false;

    RenderLoopback() {
        ComPtr<IMMDeviceEnumerator> enumerator;
        check_wasapi(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&enumerator)));
        ComPtr<IMMDevice> endpoint;
        check_wasapi(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint));
        check_wasapi(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(client.GetAddressOf())));
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = kAudioChannels;
        format.nSamplesPerSec = kAudioSampleRate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = static_cast<WORD>(kAudioChannels * sizeof(float));
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        check_wasapi(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            600000, 0, &format, nullptr)); // 60 ms shared buffer in 100 ns units.
        check_wasapi(client->GetBufferSize(&capacity));
        if (capacity == 0 || capacity > kAudioSampleRate)
            throw std::runtime_error("Invalid WASAPI loopback buffer capacity");
        check_wasapi(client->GetService(IID_PPV_ARGS(&capture)));
    }

    void start() {
        check_wasapi(client->Start());
        started = true;
    }
    ~RenderLoopback() { if (started) (void)client->Stop(); }
};

struct RenderOutput {
    ComPtr<IAudioClient> client;
    UINT32 capacity = 0;
    RenderOutput() {
        ComPtr<IMMDeviceEnumerator> enumerator;
        check_wasapi(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)));
        ComPtr<IMMDevice> device;
        check_wasapi(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device));
        check_wasapi(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(client.GetAddressOf())));
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = kAudioChannels;
        format.nSamplesPerSec = kAudioSampleRate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = static_cast<WORD>(kAudioChannels * sizeof(float));
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        check_wasapi(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            600000, 0, &format, nullptr)); // 60 ms device buffer; polled every 5 ms
        check_wasapi(client->GetBufferSize(&capacity));
    }
    ~RenderOutput() { if (client) (void)client->Stop(); }
};
void retry_wait(std::stop_token stop) {
    for (int i = 0; i < 100 && !stop.stop_requested(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

std::uint64_t monotonic_us() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now().time_since_epoch()).count());
}
} // namespace

void capture_system_audio(std::stop_token stop, const std::function<bool()>& allowed,
    const std::function<void(std::span<const std::uint8_t>, std::uint64_t)>& send,
    const std::function<void(const char*)>& log, std::uint32_t bitrate_bps) {
    const auto active = [&] { return !stop.stop_requested() && allowed(); };
    if (!active()) return;
    try {
        ComApartment apartment;
        std::uint64_t timestamp = 0;
        while (active()) {
            try {
                RenderLoopback source;
                OpusAudioEncoder encoder(bitrate_bps);
                std::vector<float> scratch(static_cast<std::size_t>(source.capacity) * kAudioChannels);
                std::array<float, kFrameSize> frame{};
                std::size_t filled = 0;
                bool reset_time = true;
                if (!active()) return;
                source.start();
                while (active()) {
                    UINT32 frames = 0;
                    check_wasapi(source.capture->GetNextPacketSize(&frames));
                    if (!frames) {
                        std::this_thread::sleep_for(5ms);
                        continue;
                    }
                    if (!active()) return;
                    BYTE* data = nullptr;
                    DWORD flags = 0;
                    const HRESULT result = source.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                    if (result == AUDCLNT_S_BUFFER_EMPTY) {
                        std::this_thread::sleep_for(5ms);
                        continue;
                    }
                    check_wasapi(result);
                    const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    const bool valid = frames <= source.capacity && (silent || data != nullptr);
                    const auto samples = static_cast<std::size_t>(frames) * kAudioChannels;
                    if (valid && silent) std::fill_n(scratch.data(), samples, 0.0f);
                    if (valid && !silent) std::memcpy(scratch.data(), data, samples * sizeof(float));
                    // Driver-owned storage never escapes GetBuffer/ReleaseBuffer.
                    check_wasapi(source.capture->ReleaseBuffer(frames));
                    if (!valid) throw std::runtime_error("Invalid WASAPI loopback packet");

                    const auto now = monotonic_us();
                    if (reset_time || (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ||
                        now > timestamp + 200000) {
                        timestamp = (std::max)(timestamp, now / kFrameUs * kFrameUs);
                        filled = 0;
                        reset_time = false;
                    }
                    for (std::size_t offset = 0; offset < samples && active();) {
                        const auto count = (std::min)(kFrameSize - filled, samples - offset);
                        std::copy_n(scratch.data() + offset, count, frame.data() + filled);
                        filled += count;
                        offset += count;
                        if (filled != kFrameSize) continue;
                        const auto packet = encoder.encode(frame);
                        if (active()) send(packet, timestamp);
                        timestamp += kFrameUs;
                        filled = 0;
                    }
                }
            } catch (const std::exception& error) {
                if (active() && log) log(error.what());
                for (int waited = 0; waited < 100 && active(); ++waited)
                    std::this_thread::sleep_for(10ms);
            }
        }
    } catch (const std::exception& error) {
        if (active() && log) log(error.what());
    }
}

struct AudioPlayback::Impl {
    std::mutex mutex;
    AudioJitterBuffer jitter;
    AudioLog log;
    // Last member: worker joins before everything it accesses is destroyed.
    std::jthread worker;
    explicit Impl(AudioLog value) : log(std::move(value)), worker([this](std::stop_token stop) { run(stop); }) {}
    void run(std::stop_token stop) {
        try {
            ComApartment com;
            while (!stop.stop_requested()) {
                try {
                    RenderOutput device;
                    ComPtr<IAudioRenderClient> render;
                    check_wasapi(device.client->GetService(IID_PPV_ARGS(&render)));
                    OpusAudioDecoder decoder;
                    { std::lock_guard lock(mutex); jitter.clear(); }
                    std::vector<float> pending;
                    auto next = Clock::now();
                    check_wasapi(device.client->Start());
                    while (!stop.stop_requested()) {
                        const auto now = Clock::now();
                        if (now >= next) {
                            std::optional<AudioJitterBuffer::Packet> packet;
                            { std::lock_guard lock(mutex); packet = jitter.pop(); }
                            if (packet) {
                                try {
                                    auto pcm = decoder.decode(packet->bytes);
                                    if (pending.size() > kAudioFrameSamples * kAudioChannels * 3) pending.clear();
                                    pending.insert(pending.end(), pcm.begin(), pcm.end());
                                } catch (const std::exception& e) { if (log) log(e.what()); }
                            }
                            next += std::chrono::milliseconds(20);
                            if (now - next > std::chrono::milliseconds(40)) next = now + std::chrono::milliseconds(20);
                        }
                        UINT32 padding = 0;
                        check_wasapi(device.client->GetCurrentPadding(&padding));
                        const auto frames = (std::min)(device.capacity - (std::min)(padding, device.capacity),
                            static_cast<UINT32>(pending.size() / kAudioChannels));
                        if (frames) {
                            BYTE* output = nullptr;
                            check_wasapi(render->GetBuffer(frames, &output));
                            std::memcpy(output, pending.data(), frames * kAudioChannels * sizeof(float));
                            check_wasapi(render->ReleaseBuffer(frames, 0));
                            pending.erase(pending.begin(), pending.begin() + frames * kAudioChannels);
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                } catch (const std::exception& e) {
                    if (log) log(e.what());
                    retry_wait(stop);
                }
            }
        } catch (const std::exception& e) { if (log) log(e.what()); }
    }
};
AudioPlayback::AudioPlayback(AudioLog log) : impl_(std::make_unique<Impl>(std::move(log))) {}
AudioPlayback::~AudioPlayback() = default;
void AudioPlayback::enqueue(std::vector<std::uint8_t> packet, std::uint32_t timestamp) {
    std::lock_guard lock(impl_->mutex);
    (void)impl_->jitter.push({timestamp, std::move(packet)});
}
} // namespace remoe
