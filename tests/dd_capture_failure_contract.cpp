// Proves DesktopCapture::acquire() reports a transient failure by returning
// false rather than throwing.
//
// The DD host (remoe_host.exe) used to die whenever the display topology
// changed. Turning off the 10-bit monitor produced
//   IDXGIOutput1::DuplicateOutput after desktop switch failed, HRESULT=0x80004005
// and switching from a 3440x1440 output to a 1920x1080 one produced
//   CreateVideoProcessorInputView(capture scaler) failed, HRESULT=0x80070057
// Both were thrown from desktop_capture.cpp, escaped the session loop (which
// only tested the boolean return value) and aborted the session. The capture
// log recorded "session aborted by unhandled exception" and the phone dropped.
//
// The contract now is: acquire() returns false for any recoverable capture
// failure, and only throws for a programming error reachable at construction
// (an out-of-range output index, a null device). The shared capture-recovery
// block in the session loop then backs off and rebuilds, keeping the session
// alive - the same behaviour the GDI host already had.
//
// A test-only friend releases the output without depending on the class layout.
#include "desktop_capture.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace remoe {
struct DesktopCaptureFailureTest {
    static void invalidate_output(DesktopCapture& capture) {
        capture.release_output();
        capture.output_.Reset();
    }
};
} // namespace remoe

namespace {
int failures = 0;

void check(bool condition, const char* what) {
    std::printf("  [%s] %s\n", condition ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    if (!condition) ++failures;
}

} // namespace

int main() {
    // Unbuffered: this harness is meant to run under a test runner that may not
    // flush a crashed process's buffered stdout.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("DesktopCapture acquire() failure contract\n");

    // The setup needs an interactive output and a driver that exposes DXGI
    // duplication. Do not turn unrelated setup failures or acquire() failures
    // into skips. Report the actual cause even on a fully buffered CI runner.
    std::optional<remoe::DesktopCapture> fixture;
    try {
        fixture.emplace(0);
    } catch (const std::exception& error) {
        const std::string_view reason(error.what());
        const bool unavailable =
            reason == "display output index is out of range" ||
            reason == "Query IDXGIOutput1 failed, HRESULT=0x80004002" ||
            reason == "Query ID3D11VideoDevice failed, HRESULT=0x80004002" ||
            reason == "Query ID3D11VideoContext failed, HRESULT=0x80004002" ||
            reason == "D3D11CreateDevice failed, HRESULT=0x887A0004" ||
            reason == "IDXGIOutput1::DuplicateOutput failed, HRESULT=0x887A0004" ||
            reason == "IDXGIOutput1::DuplicateOutput failed, HRESULT=0x887A0028";
        std::fprintf(stderr, "%s: desktop capture setup: %s\n",
                     unavailable ? "SKIP" : "FAILED", error.what());
        return unavailable ? 77 : 1;
    }
    auto& capture = *fixture;
    std::printf("  capture constructed (%ux%u)\n", capture.width(), capture.height());

    // The destination texture the caller supplies. DesktopCapture::acquire
    // scales the captured desktop into this texture.
    D3D11_TEXTURE2D_DESC description{};
    description.Width = capture.width();
    description.Height = capture.height();
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> destination;
    const HRESULT created = capture.device()->CreateTexture2D(&description, nullptr, &destination);
    if (FAILED(created)) {
        std::printf("  could not create the destination texture, HRESULT=0x%08lX\n",
                    static_cast<unsigned long>(created));
        std::printf("FAILED (1 failure(s))\n");
        return 1;
    }

    // Baseline: a healthy capture does not throw, and it must not look like a
    // FAILURE. Whether it yields a frame or reports no_frame depends on whether
    // anything on the desktop moved during the timeout.
    //
    // ★ Measured 2026-09-27: even the FIRST AcquireNextFrame after
    // DuplicateOutput does not hand back the current desktop image on this
    // machine - a motionless desktop times out exactly like every call after it.
    // An assertion requiring a frame here therefore fails on a quiet machine,
    // which is precisely what an earlier revision of this test did. The invariant
    // that matters is the one the session loop depends on: no frame is not an
    // error.
    bool baseline_threw = false;
    bool baseline_ok = false;
    bool baseline_no_frame = false;
    try {
        baseline_ok = capture.acquire(destination.Get(), capture.width(), capture.height(),
                                      std::chrono::milliseconds(250), baseline_no_frame);
    } catch (const std::exception& error) {
        baseline_threw = true;
        std::printf("  baseline threw unexpectedly: %s\n", error.what());
    }
    check(!baseline_threw, "healthy acquire() does not throw");
    check(baseline_ok || baseline_no_frame,
          "healthy acquire() is a frame or no-frame, never a failure");
    if (!baseline_ok) {
        std::printf("  note: nothing changed on the desktop within 250ms\n");
    }

    // Rebuild on the original output after releasing its duplication. This
    // exercises the recovery order even on machines with one monitor.
    capture.release_output();
    {
        remoe::DesktopCapture rebuilt(0);
        check(rebuilt.width() != 0 && rebuilt.height() != 0,
              "a rebuilt capture against the released output succeeds");
    }

    // The next duplication attempt must return E_FAIL, not a static frame.
    remoe::DesktopCaptureFailureTest::invalidate_output(capture);

    bool threw = false;
    bool returned_false = false;
    std::string message;
    // ★ A genuine failure must NOT be reported as no_frame. The session loop
    // backs off and rebuilds for a failure, and merely carries on for no_frame:
    // misreporting a broken duplication as "the screen is still" would retry at
    // 10Hz forever and never repair anything.
    bool failure_no_frame = true;
    try {
        returned_false = !capture.acquire(destination.Get(), capture.width(), capture.height(),
                                          std::chrono::milliseconds(250), failure_no_frame);
    } catch (const std::exception& error) {
        threw = true;
        message = error.what();
    } catch (...) {
        std::printf("  acquire() threw something that is not std::exception\n");
        ++failures;
    }

    check(!threw, "a recreate failure does not throw");
    check(returned_false, "a recreate failure returns false so recovery can run");
    check(!failure_no_frame, "a recreate failure is a failure, not no-frame");
    if (threw) {
        std::printf("  unexpected exception: %s\n", message.c_str());
    }

    std::printf("%s (%d failure(s))\n", failures == 0 ? "ALL PASS" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
