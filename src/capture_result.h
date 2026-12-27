#pragma once

#include <dxgi.h>

namespace remoe {

enum class CaptureResult { Frame, NoFrame, Unavailable, InvalidFrame };

namespace capture_detail {

enum class DuplicationAcquire { Frame, Timeout, RetryDuplication, Failed };
enum class DuplicationMode { Legacy, Host };

constexpr bool is_retryable_duplication_error(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_ACCESS_LOST || hr == E_ACCESSDENIED ||
           hr == DXGI_ERROR_UNSUPPORTED || hr == DXGI_ERROR_SESSION_DISCONNECTED;
}

constexpr bool is_retryable_duplication_creation_error(HRESULT hr, DuplicationMode mode) noexcept {
    // A display mode change may surface as E_FAIL from DuplicateOutput.
    return is_retryable_duplication_error(hr) ||
           (mode == DuplicationMode::Host && (hr == E_FAIL || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE));
}

constexpr bool is_invalid_frame_processing_error(HRESULT hr, DuplicationMode mode) noexcept {
    return mode == DuplicationMode::Host && (hr == E_INVALIDARG || hr == E_FAIL);
}

constexpr DuplicationAcquire classify_duplication_acquire(HRESULT hr) noexcept {
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return DuplicationAcquire::Timeout;
    if (is_retryable_duplication_error(hr)) return DuplicationAcquire::RetryDuplication;
    return FAILED(hr) ? DuplicationAcquire::Failed : DuplicationAcquire::Frame;
}

// Construct only after AcquireNextFrame succeeds; keep the duplication alive
// until the guard is destroyed, even when the frame is rejected.
template <typename Owner>
struct DuplicationFrameRelease {
    explicit DuplicationFrameRelease(const Owner& duplication) noexcept : duplication_(duplication) {}
    DuplicationFrameRelease(const DuplicationFrameRelease&) = delete;
    DuplicationFrameRelease& operator=(const DuplicationFrameRelease&) = delete;
    ~DuplicationFrameRelease() { duplication_->ReleaseFrame(); }
private:
    Owner duplication_;
};

} // namespace capture_detail
} // namespace remoe
