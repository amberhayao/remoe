// Compile this standalone translation unit only, with the capture source directory
// first on the include path. It tests the internal guard, not a graphics device.
#include "desktop_capture.cpp"

#include <cstdio>

namespace {

// Keep storage alive at a zero COM reference count so a premature final Release
// is observable without relying on an actual use-after-free crash.
class FakeDuplication final : public IDXGIOutputDuplication {
public:
    ULONG refs = 1;
    unsigned released_frames = 0;
    unsigned calls_after_final_release = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** object) override {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetDesc(DXGI_OUTDUPL_DESC*) override {}
    HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT, DXGI_OUTDUPL_FRAME_INFO*, IDXGIResource**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(UINT, RECT*, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameMoveRects(UINT, DXGI_OUTDUPL_MOVE_RECT*, UINT*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetFramePointerShape(UINT, void*, UINT*,
        DXGI_OUTDUPL_POINTER_SHAPE_INFO*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MapDesktopSurface(DXGI_MAPPED_RECT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ReleaseFrame() override {
        ++released_frames;
        if (refs == 0) {
            ++calls_after_final_release;
            return DXGI_ERROR_INVALID_CALL;
        }
        return S_OK;
    }
};

bool check(bool condition, const char* name) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    return condition;
}

} // namespace

int main() {
    bool ok = true;
    {
        FakeDuplication fake;
        Microsoft::WRL::ComPtr<IDXGIOutputDuplication> capture_owner;
        capture_owner.Attach(&fake);
        {
            remoe::DuplicationFrameRelease frame{capture_owner};
            capture_owner.Reset(); // Same lifetime transition as failed resource.As().
            ok &= check(fake.refs == 1, "guard keeps duplication alive after capture reset");
        }
        ok &= check(fake.released_frames == 1 && fake.calls_after_final_release == 0 && fake.refs == 0,
                    "error path releases one frame before the final COM release");
    }
    {
        FakeDuplication fake;
        Microsoft::WRL::ComPtr<IDXGIOutputDuplication> capture_owner;
        capture_owner.Attach(&fake);
        {
            remoe::DuplicationFrameRelease frame{capture_owner};
        }
        ok &= check(fake.released_frames == 1 && fake.calls_after_final_release == 0 && fake.refs == 1,
                    "normal path releases one frame and leaves capture ownership intact");
    }
    return ok ? 0 : 1;
}
