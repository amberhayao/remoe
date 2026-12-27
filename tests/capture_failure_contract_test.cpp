#include "capture_result.h"
#include "dd_capture_recovery.h"

#include <iostream>
#include <memory>
#include <stdexcept>

namespace {

using namespace std::chrono_literals;
using remoe::CaptureResult;
using Recovery = remoe::DdCaptureRecovery;
using Probe = Recovery::Probe;
using Action = Recovery::Action;
using remoe::capture_detail::DuplicationFrameRelease;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void check_hresult_classification() {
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
        {DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, DuplicationAcquire::Failed, "duplication resource limit is specific to creation"},
        {DXGI_ERROR_DEVICE_REMOVED, DuplicationAcquire::Failed, "removed device"},
        {DXGI_ERROR_DEVICE_RESET, DuplicationAcquire::Failed, "reset device"},
        {E_INVALIDARG, DuplicationAcquire::Failed, "invalid operation"},
        {E_FAIL, DuplicationAcquire::Failed, "unexpected failure"},
    };
    for (const auto& test : cases) {
        require(classify_duplication_acquire(test.result) == test.expected, test.name);
        require(is_retryable_duplication_error(test.result) ==
            (test.expected == DuplicationAcquire::RetryDuplication), test.name);
    }
    constexpr auto host = DuplicationMode::Host;
    constexpr auto legacy = DuplicationMode::Legacy;
    require(is_retryable_duplication_creation_error(E_FAIL, host), "generic mode-change failure must be retryable at creation");
    require(is_retryable_duplication_creation_error(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, host), "resource limit must be retryable");
    require(!is_retryable_duplication_creation_error(E_INVALIDARG, host), "invalid initialization must use media recovery");
    require(!is_retryable_duplication_creation_error(DXGI_ERROR_DEVICE_REMOVED, host), "removed device must use media recovery");
    require(is_invalid_frame_processing_error(E_INVALIDARG, host), "invalid video view during scaling drops only the frame");
    require(!is_invalid_frame_processing_error(DXGI_ERROR_DEVICE_RESET, host), "reset during scaling must use media recovery");
    require(!is_invalid_frame_processing_error(E_INVALIDARG, legacy) &&
            !is_retryable_duplication_creation_error(E_FAIL, legacy) &&
            is_retryable_duplication_creation_error(DXGI_ERROR_ACCESS_LOST, legacy), "recorder error contract changed");
}

void check_release_contract() {
    struct Duplication {
        unsigned& released;
        void ReleaseFrame() { ++released; }
    };
    unsigned released = 0;
    auto duplication = std::make_shared<Duplication>(Duplication{released});
    std::weak_ptr<Duplication> observed = duplication;
    const auto finish = [&](bool usable) {
        DuplicationFrameRelease guard{duplication};
        return usable ? CaptureResult::Frame : CaptureResult::InvalidFrame;
    };
    require(finish(true) == CaptureResult::Frame && released == 1, "valid frame must be released once");
    require(finish(false) == CaptureResult::InvalidFrame && released == 2, "invalid frame must be released once");
    try {
        DuplicationFrameRelease guard{duplication};
        duplication.reset(); // The capture side can abandon the old output first.
        require(!observed.expired(), "acquired frame lost its duplication before ReleaseFrame");
        throw std::logic_error("simulated capture error");
    } catch (const std::logic_error&) {}
    require(released == 3 && observed.expired(), "throwing capture must release the frame and owner once");
}

void check_idle_and_unavailable() {
    Recovery recovery;
    auto now = Recovery::Clock::time_point{};
    for (unsigned i = 0; i < 120; ++i, now += 100ms) {
        require(recovery.probe(now, true) == Probe::Capture, "long idle desktop was throttled");
        require(recovery.observe(CaptureResult::NoFrame, now) == Action::None && !recovery.recovering(),
                "idle desktop triggered recovery");
    }
    const auto delays = {100ms, 200ms, 400ms, 800ms, 1600ms, 2000ms, 2000ms, 2000ms};
    for (const auto delay : delays) {
        require(recovery.observe(CaptureResult::Unavailable, now) == Action::None,
                "ordinary desktop loss must not request a second rebuild");
        require(recovery.probe(now + delay - 1ms, true) == Probe::Wait, "unavailable probe attempted too early");
        require(recovery.probe(now + delay, true) == Probe::Capture, "unavailable backoff did not end on time");
        require(recovery.probe(now + 1ms, false) == Probe::Stop &&
                recovery.probe(now + delay, false) == Probe::Stop, "disconnect must win during and after backoff");
        now += delay;
    }
    require(recovery.observe(CaptureResult::NoFrame, now) == Action::None && recovery.recovering(),
            "idle probe is neither failed capture nor evidence of recovery");
    require(recovery.probe(now, true) == Probe::Capture, "idle probe extended the backoff");
}

void check_invalid_frames_and_stability() {
    Recovery recovery;
    auto now = Recovery::Clock::time_point{};
    const auto delays = {100ms, 200ms, 400ms, 800ms, 1600ms, 2000ms, 2000ms, 2000ms, 2000ms, 2000ms};
    unsigned failures = 0;
    for (const auto delay : delays) {
        const auto expected = ++failures % 5 == 0 ? Action::RecreateDuplication : Action::None;
        require(recovery.observe(CaptureResult::InvalidFrame, now) == expected, "wrong rebuild cadence for bad frames");
        require(recovery.probe(now + delay - 1ms, true) == Probe::Wait, "invalid frame did not delay its next probe");
        now += delay;
        require(recovery.probe(now, true) == Probe::Capture, "invalid frame delayed its next probe too long");
        require(recovery.observe(CaptureResult::Frame, now) == Action::None && recovery.recovering(),
                "one good frame cleared failure history");
        now += 10ms;
    }
    require(recovery.observe(CaptureResult::Frame, now) == Action::None, "two good frames cleared failure history");
    require(recovery.observe(CaptureResult::NoFrame, now + 500ms) == Action::None, "timeout triggered recovery");
    require(recovery.observe(CaptureResult::Frame, now + 600ms) == Action::None, "short burst cleared the backoff early");
    now += 1500ms;
    require(recovery.observe(CaptureResult::Frame, now) == Action::Stabilized && !recovery.recovering(),
            "stable capture did not clear the backoff");
    require(recovery.observe(CaptureResult::InvalidFrame, now) == Action::None &&
            recovery.probe(now + 100ms, true) == Probe::Capture, "next fault did not restart from base backoff");
}

} // namespace

int main() {
    try {
        check_hresult_classification();
        check_release_contract();
        check_idle_and_unavailable();
        check_invalid_frames_and_stability();
        std::cout << "DD status, frame ownership, retry, stabilization and disconnect checks passed." << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
