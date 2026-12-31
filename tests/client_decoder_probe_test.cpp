#include "client_decoder_probe.h"

#include <atomic>
#include <future>
#include <iostream>

namespace {
std::atomic<int> devices{0};
std::atomic<int> probes{0};
}

// Link the client cache against a simulated transient D3D failure and three
// decoder results. The test needs neither a graphics driver nor a media runtime.
namespace remoe {
Microsoft::WRL::ComPtr<ID3D11Device> VideoWindow::create_render_device(
    Microsoft::WRL::ComPtr<IDXGIFactory2>*) {
    if (++devices == 1) throw std::runtime_error("device temporarily unavailable");
    return {};
}

std::vector<DecoderSupport> probe_video_decoders(ID3D11Device*, std::stop_token) {
    ++probes;
    return {{.codec = VideoCodec::Av1, .vpl = true},
            {.codec = VideoCodec::H265},
            {.codec = VideoCodec::H264, .mf = true}};
}
} // namespace remoe

int main() {
    using namespace remoe;
    std::stop_source cancelled;
    cancelled.request_stop();
    try {
        (void)client_decoder_support(cancelled.get_token());
        return 6;
    } catch (const ClientSessionError& error) {
        if (error.stage != ClientSessionError::Interrupted || devices != 0) return 7;
    }
    try {
        (void)client_decoder_support();
        return 1;
    } catch (const ClientSessionError& error) {
        if (error.stage != ClientSessionError::Graphics) return 2;
    }

    auto launcher = std::async(std::launch::async, [] { return &client_decoder_support(); });
    auto session = std::async(std::launch::async, automatic_video_codecs);
    const auto* rows = launcher.get();
    if (rows != &client_decoder_support() || rows->size() != 3 || (*rows)[1].available()) return 3;
    const std::vector<VideoCodec> expected{VideoCodec::Av1, VideoCodec::H264};
    if (session.get() != expected || automatic_video_codecs() != expected) return 4;
    if (devices != 2 || probes != 1) return 5;
    std::cout << "Launcher and automatic sessions shared one successful probe.\n";
    return 0;
}
