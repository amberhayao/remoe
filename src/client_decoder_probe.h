#pragma once

#include "client_session_error.h"
#include "video_decoder.h"
#include "video_window.h"

namespace remoe {

// Share only the capability data. The probe's D3D device and decoder sessions
// are destroyed on the probing thread. A failed initialization can be retried.
inline const std::vector<DecoderSupport>& client_decoder_support(std::stop_token stop = {}) {
    static const auto support = [stop] {
        if (stop.stop_requested()) throw ClientSessionError(ClientSessionError::Interrupted);
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        try {
            device = VideoWindow::create_render_device();
        } catch (const std::runtime_error&) {
            throw ClientSessionError(ClientSessionError::Graphics);
        }
        return probe_video_decoders(device.Get(), stop);
    }();
    return support;
}

inline std::vector<VideoCodec> automatic_video_codecs() {
    std::vector<VideoCodec> codecs;
    for (const auto& entry : client_decoder_support()) {
        if (entry.available()) codecs.push_back(entry.codec);
    }
    return codecs;
}

} // namespace remoe
