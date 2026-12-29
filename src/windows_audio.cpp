#include "windows_audio.h"
#include "audio_jitter_buffer.h"
#include "opus_audio.h"
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace remoe {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
void check(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error("WASAPI HRESULT=" + std::to_string(static_cast<unsigned long>(hr)));
}
struct ComApartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComApartment() { check(hr); }
    ~ComApartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
};
struct AudioDevice {
    ComPtr<IAudioClient> client;
    UINT32 capacity = 0;
    explicit AudioDevice(bool loopback) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)));
        ComPtr<IMMDevice> device;
        check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device));
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(client.GetAddressOf())));
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = kAudioChannels;
        format.nSamplesPerSec = kAudioSampleRate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = format.nChannels * sizeof(float);
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0),
            600000, 0, &format, nullptr)); // 60 ms device buffer; polled every 5 ms
        check(client->GetBufferSize(&capacity));
    }
    ~AudioDevice() { if (client) client->Stop(); }
};
void retry_wait(std::stop_token stop) {
    for (int i = 0; i < 100 && !stop.stop_requested(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
}
void capture_system_audio(std::stop_token stop,
    std::function<bool(std::vector<std::uint8_t>, std::uint64_t)> send, AudioLog log,
    std::uint32_t bitrate_bps, std::function<bool()> active) {
    const auto running = [&] { return !stop.stop_requested() && (!active || active()); };
    try {
        if (!running()) return;
        ComApartment com;
        while (running()) {
            try {
                AudioDevice device(true);
                ComPtr<IAudioCaptureClient> capture;
                check(device.client->GetService(IID_PPV_ARGS(&capture)));
                OpusAudioEncoder encoder(bitrate_bps);
                std::vector<float> pending;
                std::uint64_t timestamp = 0;
                check(device.client->Start());
                while (running()) {
                    UINT32 count = 0;
                    check(capture->GetNextPacketSize(&count));
                    while (count && running()) {
                        BYTE* data = nullptr; DWORD flags = 0;
                        check(capture->GetBuffer(&data, &count, &flags, nullptr, nullptr));
                        // Always release the WASAPI buffer before encoding/callbacks.
                        try {
                            const auto now_us = static_cast<std::uint64_t>(std::chrono::duration_cast<
                                std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
                            if (!timestamp || (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ||
                                now_us > timestamp + 200000) {
                                pending.clear();
                                timestamp = now_us / 20000 * 20000;
                            }
                            const auto old = pending.size();
                            pending.resize(old + static_cast<std::size_t>(count) * kAudioChannels, 0.0f);
                            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT))
                                std::memcpy(pending.data() + old, data, count * kAudioChannels * sizeof(float));
                        } catch (...) { capture->ReleaseBuffer(count); throw; }
                        check(capture->ReleaseBuffer(count));
                        constexpr std::size_t frame = kAudioFrameSamples * kAudioChannels;
                        std::size_t offset = 0;
                        while (pending.size() - offset >= frame) {
                            auto packet = encoder.encode(std::span<const float>(pending.data() + offset, frame));
                            if (!running()) return;
                            (void)send(std::move(packet), timestamp);
                            timestamp += 20000;
                            offset += frame;
                        }
                        pending.erase(pending.begin(), pending.begin() + offset);
                        check(capture->GetNextPacketSize(&count));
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
struct AudioPlayback::Impl {
    std::mutex mutex;
    std::condition_variable_any packet_ready;
    AudioJitterBuffer jitter;
    AudioLog log;
    // Last member: worker joins before everything it accesses is destroyed.
    std::jthread worker;
    explicit Impl(AudioLog value) : log(std::move(value)), worker([this](std::stop_token stop) { run(stop); }) {}
    void run(std::stop_token stop) {
        try {
            {
                std::unique_lock lock(mutex);
                if (!packet_ready.wait(lock, stop, [&] { return jitter.size() != 0; })) return;
            }
            if (stop.stop_requested()) return;
            ComApartment com;
            while (!stop.stop_requested()) {
                try {
                    AudioDevice device(false);
                    ComPtr<IAudioRenderClient> render;
                    check(device.client->GetService(IID_PPV_ARGS(&render)));
                    OpusAudioDecoder decoder;
                    std::vector<float> pending;
                    auto next = Clock::now();
                    check(device.client->Start());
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
                        check(device.client->GetCurrentPadding(&padding));
                        const auto frames = (std::min)(device.capacity - padding,
                            static_cast<UINT32>(pending.size() / kAudioChannels));
                        if (frames) {
                            BYTE* output = nullptr;
                            check(render->GetBuffer(frames, &output));
                            std::memcpy(output, pending.data(), frames * kAudioChannels * sizeof(float));
                            check(render->ReleaseBuffer(frames, 0));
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
    if (impl_->jitter.push({timestamp, std::move(packet)})) impl_->packet_ready.notify_one();
}
} // namespace remoe
