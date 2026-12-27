#pragma once

#include <cstdint>
#include <optional>

namespace remoe::clipboard_detail {

struct PrivacyFormats {
    unsigned int exclude_from_monitor;
    unsigned int viewer_ignore;
    unsigned int allow_history;
    unsigned int allow_cloud;
};

// Call with the clipboard open. next_format returns 0 at the end and nullopt on
// failure. read_dword returns nullopt when a present marker cannot be read.
template <typename NextFormat, typename ReadDword>
bool allows_text_sync(PrivacyFormats formats, NextFormat next_format, ReadDword read_dword) {
    if (!formats.exclude_from_monitor || !formats.viewer_ignore ||
        !formats.allow_history || !formats.allow_cloud) {
        return false;
    }

    bool has_history_marker = false;
    bool has_cloud_marker = false;
    unsigned int previous = 0;
    for (;;) {
        const auto next = next_format(previous);
        if (!next) return false;
        if (*next == 0) break;
        if (*next == formats.exclude_from_monitor || *next == formats.viewer_ignore) return false;
        if (*next == formats.allow_history) has_history_marker = true;
        if (*next == formats.allow_cloud) has_cloud_marker = true;
        previous = *next;
    }

    // History and cloud permissions are independent. Only an explicit 1 permits
    // sync when a marker is present; 0, malformed data and read errors deny it.
    return (!has_history_marker || read_dword(formats.allow_history) == 1u) &&
           (!has_cloud_marker || read_dword(formats.allow_cloud) == 1u);
}

} // namespace remoe::clipboard_detail
