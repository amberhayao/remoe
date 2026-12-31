#pragma once

#if REMOE_ENABLE_PAIRED_DIRECT
#include "direct_client_panel.h"
#endif

#include <cstdint>
#include <functional>
#include <string>

namespace remoe {

struct ClientLaunchSelection {
    std::string invite_url;
#if REMOE_ENABLE_PAIRED_DIRECT
    std::unique_ptr<DirectClientTarget> direct_target;
#endif
    std::uint32_t fps = 60;
    std::uint32_t bitrate_mbps = 20;
    std::uint32_t scale_percent = 100;
    bool fixed_quality = false;
    std::uint32_t quality = 28;
    // "auto" lets the host pick the best of what this machine can decode; "av1" / "h265" /
    // "h264" force exactly one. ★ A forced value restricts the SDP OFFER, because the offer is
    // what decides the codec (the in-band report arrives after SDP is negotiated).
    std::string codec = "auto";
    bool receive_audio = false;
    bool files = false;
    bool weak_network = false;
    std::uint32_t audio_bitrate_kbps = 96;
};

void show_client_launcher(std::function<void(const ClientLaunchSelection&)> start_session,
                          std::string initial_codec = "auto");

}  // namespace remoe
