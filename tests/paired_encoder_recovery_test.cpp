#include "../src/paired_encoder_recovery.h"

#ifdef NDEBUG
#undef NDEBUG // These checks must run in the Release test build too.
#endif
#include <cassert>
#include <chrono>

using namespace remoe::paired_encoder_recovery;
using namespace std::chrono_literals;

int main() {
    const SessionFailure failure("localized diagnostic");
    assert(is_session_failure(failure));
    // Text is not an error code. The same words from an unrelated stage must not retry.
    assert(!is_session_failure(std::runtime_error(failure.what())));
    assert(!is_session_failure(std::invalid_argument("invalid input")));

    Recovery recovery;
    auto now = Recovery::Clock::time_point{};
    assert(!recovery.pending() && !recovery.ready(now));
    assert(recovery.can_send(false) && !recovery.sent(true));
    const auto fail_and_wait = [&](auto delay) {
        const bool retry = recovery.failed(now);
        assert(retry && recovery.pending());
        assert(!recovery.can_send(true) && !recovery.sent(true));
        assert(!recovery.ready(now + delay - 1ms));
        now += delay;
        assert(recovery.ready(now));
    };

    fail_and_wait(250ms); // initial CBR Reset or frame submission error
    fail_and_wait(500ms); // factory/rebinding failure
    recovery.rebuilt();
    assert(!recovery.pending() && recovery.failures() == 2);
    assert(recovery.needs_key_frame() && !recovery.can_send(false) && recovery.can_send(true));
    assert(!recovery.sent(false)); // a delta cannot complete recovery
    assert(recovery.failures() == 2); // empty or dropped output leaves the same state
    fail_and_wait(1000ms); // submission fails again before real output
    fail_and_wait(2000ms);
    fail_and_wait(2000ms);
    assert(!recovery.failed(now));
    assert(recovery.failures() == Recovery::kMaxFailures);
    assert(!recovery.ready(now + 1h));

    recovery = Recovery{};
    fail_and_wait(250ms);
    recovery.rebuilt();
    assert(recovery.sent(true));
    assert(!recovery.needs_key_frame() && recovery.failures() == 0 && recovery.can_send(false));
    fail_and_wait(250ms); // a separate outage starts with a fresh budget
}
