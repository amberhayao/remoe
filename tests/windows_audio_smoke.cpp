#include "windows_audio.h"
#include "opus_audio.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <mutex>
#include <thread>
using namespace std::chrono_literals;
int main() {
    // Only skip when this machine has no active render endpoint. Other WASAPI
    // failures on an available device are real failures, not silent skips.
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    Microsoft::WRL::ComPtr<IMMDevice> endpoint;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (SUCCEEDED(hr)) hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint);
    if (SUCCEEDED(hr)) {
        Microsoft::WRL::ComPtr<IAudioEndpointVolume> volume;
        if (SUCCEEDED(endpoint->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(volume.GetAddressOf())))) {
            float level = 0; BOOL muted = FALSE;
            volume->GetMasterVolumeLevelScalar(&level); volume->GetMute(&muted);
            std::cout << "Endpoint volume=" << level << " muted=" << muted << '\n';
            if (muted || level == 0) {
                std::cout << "Audio endpoint is muted; not changing user volume; hardware test skipped\n";
                volume.Reset(); endpoint.Reset(); enumerator.Reset(); CoUninitialize();
                return 77;
            }
        }
    }
    endpoint.Reset(); enumerator.Reset(); CoUninitialize();
    if (FAILED(hr)) { std::cout << "No default audio render device; hardware test skipped\n"; return 77; }
    try {
        std::atomic_int packets{0}, errors{0};
        std::mutex mutex; double energy = 0;
        remoe::OpusAudioDecoder decoder;
        auto log = [&](const char* e) { ++errors; std::cerr << e << '\n'; };
        std::jthread capture([&](std::stop_token stop) {
            remoe::capture_system_audio(stop, [&](auto packet, std::uint64_t) {
                auto pcm = decoder.decode(packet);
                std::lock_guard lock(mutex);
                for (float x : pcm) energy += x * x;
                ++packets; return true;
            }, log);
        });
        remoe::AudioPlayback playback(log);
        remoe::OpusAudioEncoder encoder;
        std::this_thread::sleep_for(200ms);
        std::vector<float> pcm(1920);
        // Quiet tone, playout -> default endpoint loopback -> Opus -> decode.
        for (int frame = 0; frame < 60; ++frame) {
            for (int i = 0; i < 960; ++i)
                pcm[2*i] = pcm[2*i+1] = 0.01f * std::sin(static_cast<float>((frame*960+i)*0.057595865));
            playback.enqueue(encoder.encode(pcm), frame * 960);
            std::this_thread::sleep_for(20ms);
        }
        std::this_thread::sleep_for(200ms);
        capture.request_stop(); capture.join();
        std::cout << "WASAPI Opus loopback packets=" << packets << " energy=" << energy << " errors=" << errors << '\n';
        return packets > 20 && energy > 0.01 && errors == 0 ? 0 : 1;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
