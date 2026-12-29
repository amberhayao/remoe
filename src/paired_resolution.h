#pragma once

#include "adaptive_resolution.h"

namespace remoe::paired_resolution {

// A validated bit 8 changes geometry semantics even on codecs/backends that
// cannot change encoded size midstream. Legacy peers still see encoder dimensions.
[[nodiscard]] constexpr Size stream_header_size(
    bool desktop_geometry, Size desktop, Size encoded) noexcept {
    return desktop_geometry ? desktop : encoded;
}

// Desktop origin is host-local (used by input/cursor); the paired header
// contains no origin. Do not rebuild an encoder or resend the same dimensions
// for a paired origin-only change. Preserve the legacy origin behavior.
[[nodiscard]] constexpr bool needs_geometry_rebuild(
    bool desktop_geometry, Size old_desktop, Size new_desktop, bool origin_changed) noexcept {
    return old_desktop != new_desktop || (!desktop_geometry && origin_changed);
}

[[nodiscard]] constexpr bool can_adapt(
    bool desktop_geometry, bool is_av1, bool adaptive_rtp_cbr) noexcept {
    return desktop_geometry && is_av1 && adaptive_rtp_cbr;
}

} // namespace remoe::paired_resolution
