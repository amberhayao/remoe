// Contract harness for remoe::GdiCapture.
//
// It pins down the three properties the host's session loop relies on:
//
//   1. A healthy acquire() returns true and does not throw.
//   2. A failed acquire() returns false and does NOT throw. The session loop
//      treats false as "no frame this time, retry" (with backoff), so a
//      transient display failure must not unwind the session. This replaced an
//      older contract where BitBlt failure threw - that made every capture
//      hiccup an unhandled exception, and before the recovery block existed it
//      killed the whole host process.
//   3. The geometry is re-read live. width()/height() must reflect the monitor
//      the index resolves to *now*, not the one present at construction, and the
//      pixel buffer must be reallocated to match. buffer_stride() reports the
//      allocated stride so callers bounding the pixel span never over-read.
//   4. The index is DXGI order. GdiCapture used to index EnumDisplayMonitors
//      positionally, which is a different list in a different order - on this
//      machine a GDI host then captured a different screen than the one
//      --list-displays named for that index, and the mouse mapped onto the
//      wrong place. The index must now name the same screen the DD host and
//      --list-displays do.
//
// BitBlt is forced to fail by deleting the memory DC out from under the object.
// There is no public API for that, so this harness reaches into the class with a
// layout-compatible mirror instead of modifying the production header.
#include "display_enum.h"
#include "gdi_capture.h"

#include <Windows.h>

#include <chrono>
#include <cstdio>
#include <string>

namespace {

// Layout-compatible view of remoe::GdiCapture. Member order and types must match
// gdi_capture.h exactly; the static_assert below guards the total size. This
// exists only so the harness can sabotage a private handle and can inspect the
// cached buffer geometry.
struct CaptureMirror {
    std::uint32_t output_index;
    std::uint32_t width;
    std::uint32_t height;
    std::int32_t left;
    std::int32_t top;
    std::wstring device_name;
    HDC screen_dc;
    HDC memory_dc;
    HBITMAP bitmap;
    HGDIOBJ previous_bitmap;
    void* pixels;
    std::uint32_t buffer_stride;
    std::uint32_t buffer_width;
    std::uint32_t buffer_height;
    bool cursor_compositing_enabled;
};

static_assert(sizeof(CaptureMirror) == sizeof(remoe::GdiCapture),
              "CaptureMirror no longer matches remoe::GdiCapture; update it");

int failures = 0;

void check(bool condition, const char* what) {
    std::printf("  [%s] %s\n", condition ? "PASS" : "FAIL", what);
    if (!condition) ++failures;
}

} // namespace

int main() {
    std::printf("GdiCapture acquire() contract\n");

    // An out-of-range index must fail cleanly at construction. The host relies
    // on this: picking a bad --output should be an error at startup, not a
    // silently black session.
    bool out_of_range_threw = false;
    try {
        remoe::GdiCapture bogus(9999);
        (void)bogus;
    } catch (const std::exception& error) {
        out_of_range_threw = true;
        std::printf("  out-of-range index rejected: %s\n", error.what());
    }
    check(out_of_range_threw, "an out-of-range output index throws at construction");

    // The index must resolve through the DXGI list (the same order --output uses
    // for both hosts and what --list-displays prints), not through the
    // EnumDisplayMonitors order. Verifying by name is the whole point: the two
    // orders differed on this machine, so a captured screen that no longer
    // matches the DXGI entry for its index is the bug this guards against.
    const auto outputs = remoe::enumerate_display_outputs();
    check(!outputs.empty(), "DXGI reports at least one display output");

    remoe::GdiCapture capture(0);

    if (!outputs.empty() && !outputs.front().device_name.empty()) {
        std::printf("  index 0 -> DXGI says %ls\n", outputs.front().device_name.c_str());
        check(capture.device_name() == outputs.front().device_name,
              "index 0 captures the screen DXGI names for index 0");
    } else {
        std::printf("  (DXGI reported no device name; skipping the order check)\n");
    }

    // Baseline: a healthy capture succeeds and does not throw.
    bool baseline_threw = false;
    bool baseline_ok = false;
    // ★ GDI must NEVER report "nothing new": BitBlt re-reads the pixels every
    // call, so a still screen yields a frame exactly like a moving one. The DD
    // back end does have that state, and conflating it with a failure is what
    // made the DD host stutter - see DesktopCapture::acquire().
    bool baseline_no_frame = true;
    try {
        baseline_ok = capture.acquire(std::chrono::milliseconds(250), baseline_no_frame);
    } catch (const std::exception& error) {
        baseline_threw = true;
        std::printf("  baseline threw unexpectedly: %s\n", error.what());
    }
    check(!baseline_threw, "healthy acquire() does not throw");
    check(baseline_ok, "healthy acquire() returns true");
    check(!baseline_no_frame, "a healthy GDI acquire() never reports no-frame");

    // The reported geometry must be self-consistent and the buffer must have
    // been allocated to match, because the session loop passes
    // buffer_stride() * height() as the pixel span length. If those disagree the
    // encoder reads past the allocation.
    const auto* mirror = reinterpret_cast<const CaptureMirror*>(&capture);
    check(mirror->width > 0 && mirror->height > 0, "geometry is non-zero");
    check(mirror->buffer_width == mirror->width,
          "buffer width matches the reported width");
    check(mirror->buffer_height == mirror->height,
          "buffer height matches the reported height");
    check(capture.buffer_stride() == mirror->width * 4,
          "buffer_stride() is the allocated stride (width * 4)");
    check(capture.stride() == capture.width() * 4,
          "stride() is the current row stride (width * 4)");

    // Re-resolving must be idempotent when nothing changed: a second acquire on
    // the same monitor must not reallocate the buffer.
    void* pixels_before = mirror->pixels;
    bool reuse_no_frame = false;
    capture.acquire(std::chrono::milliseconds(250), reuse_no_frame);
    check(mirror->pixels == pixels_before,
          "a second acquire on the same monitor reuses the buffer");

    // Failure path: delete the memory DC so BitBlt cannot succeed. acquire()
    // must report "no frame" rather than throwing, and must leave the object
    // usable for a later retry.
    auto* mutable_mirror = reinterpret_cast<CaptureMirror*>(&capture);
    if (mutable_mirror->memory_dc) {
        DeleteDC(mutable_mirror->memory_dc);
        mutable_mirror->memory_dc = nullptr;
        mutable_mirror->previous_bitmap = nullptr;
    }

    bool threw = false;
    bool returned_false = false;
    // ★ And it must be reported as a FAILURE, not as no_frame. The session loop
    // reacts to those two very differently: no_frame means "the screen is still,
    // carry on", a failure means "back off and rebuild". A broken BitBlt
    // misreported as no_frame would be retried at 10Hz forever and never
    // repaired.
    bool broken_no_frame = true;
    try {
        returned_false = !capture.acquire(std::chrono::milliseconds(250), broken_no_frame);
    } catch (const std::exception& error) {
        threw = true;
        std::printf("  broken acquire() threw: %s\n", error.what());
    } catch (...) {
        std::printf("  acquire() threw something that is not std::exception\n");
        ++failures;
    }
    check(!threw, "broken acquire() does not throw");
    check(returned_false, "broken acquire() reports no-frame by returning false");
    check(!broken_no_frame, "a broken GDI acquire() is a failure, not no-frame");

    // A rebuild must be able to produce a working capture from scratch, and must
    // preserve the cursor-compositing choice the client already made.
    bool rebuilt_ok = false;
    try {
        remoe::GdiCapture rebuilt(0);
        rebuilt.set_cursor_compositing_enabled(false);
        bool rebuilt_no_frame = false;
        rebuilt_ok = rebuilt.cursor_compositing_enabled() == false &&
                     rebuilt.acquire(std::chrono::milliseconds(250), rebuilt_no_frame) &&
                     !rebuilt_no_frame;
    } catch (const std::exception& error) {
        std::printf("  rebuild threw: %s\n", error.what());
    }
    check(rebuilt_ok, "a rebuilt capture works and keeps the cursor setting");

    std::printf("%s (%d failure(s))\n", failures == 0 ? "ALL PASS" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
