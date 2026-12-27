#include "capture_result.h"

#include <iostream>

int main() {
    using namespace remoe::capture_detail;
    const struct {
        HRESULT result;
        DuplicationAcquire expected;
        const char* name;
    } cases[]{
        {S_OK, DuplicationAcquire::Frame, "fresh frame"},
        {DXGI_ERROR_WAIT_TIMEOUT, DuplicationAcquire::Timeout, "static desktop"},
        {DXGI_ERROR_ACCESS_LOST, DuplicationAcquire::RetryDuplication, "lost duplication"},
        {E_ACCESSDENIED, DuplicationAcquire::RetryDuplication, "temporarily inaccessible desktop"},
        {DXGI_ERROR_SESSION_DISCONNECTED, DuplicationAcquire::RetryDuplication, "disconnected desktop session"},
        {DXGI_ERROR_UNSUPPORTED, DuplicationAcquire::RetryDuplication, "temporarily unsupported desktop mode"},
        {DXGI_ERROR_DEVICE_REMOVED, DuplicationAcquire::Failed, "removed device"},
        {DXGI_ERROR_DEVICE_RESET, DuplicationAcquire::Failed, "reset device"},
        {E_INVALIDARG, DuplicationAcquire::Failed, "invalid operation"},
        {E_FAIL, DuplicationAcquire::Failed, "unexpected failure"},
    };
    for (const auto& test : cases) {
        if (classify_duplication_acquire(test.result) != test.expected ||
            is_retryable_duplication_error(test.result) != (test.expected == DuplicationAcquire::RetryDuplication)) {
            std::cerr << "Incorrect capture status for " << test.name << std::endl;
            return 1;
        }
    }
    return 0;
}
