#pragma once

#include <dxgi.h>

namespace remoe {

enum class CaptureResult { Frame, NoFrame, Unavailable };

namespace capture_detail {

enum class DuplicationAcquire { Frame, Timeout, RetryDuplication, Failed };

constexpr bool is_retryable_duplication_error(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_ACCESS_LOST || hr == E_ACCESSDENIED ||
           hr == DXGI_ERROR_UNSUPPORTED || hr == DXGI_ERROR_SESSION_DISCONNECTED;
}

constexpr DuplicationAcquire classify_duplication_acquire(HRESULT hr) noexcept {
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return DuplicationAcquire::Timeout;
    if (is_retryable_duplication_error(hr)) return DuplicationAcquire::RetryDuplication;
    return FAILED(hr) ? DuplicationAcquire::Failed : DuplicationAcquire::Frame;
}

} // namespace capture_detail
} // namespace remoe
