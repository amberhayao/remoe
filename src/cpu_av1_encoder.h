#pragma once

#include "encoded_video_frame.h"
#include "protocol.h"
#include "video_encoder.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace remoe {

/**
 * NVENC-backed CPU-surface encoder for [codec] — AV1 / HEVC / H.264.
 *
 * Captured frames arrive as CPU BGRA (e.g. from `GdiCapture` on an indirect/virtual display) and are
 * uploaded into an NVENC session that runs on its own adapter. This decouples the capture surface's
 * DXGI adapter from the encoder adapter, which the Desktop Duplication path cannot do because it
 * requires both to be the same GPU.
 *
 * ★ **Throws `std::invalid_argument`** when this GPU cannot encode it (and names the codec in the
 * message). Note this path is NVENC-only by construction: the file is compiled into the GDI target,
 * which has no Intel oneVPL sources, so there is no "prefer oneVPL" fallback to make here. When step
 * 3 adds the Intel back end it has to be added to the GDI target's source list as well.
 */
std::unique_ptr<CpuVideoEncoder> create_nvenc_cpu_encoder(
    VideoCodec codec, std::uint32_t width, std::uint32_t height, std::uint32_t fps,
    std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

/**
 * What this machine can encode on the CPU-surface path — NVENC only, see the note above.
 *
 * Reported in the same shape as the desktop-duplication path's `probe_host_encoders()` so the
 * negotiation code looks the same on both. The answer is computed once per process and cached: which
 * encoders a GPU offers does not change while the host runs, and sessions come and go.
 */
std::vector<HostEncoderSupport> probe_cpu_host_encoders();

} // namespace remoe
