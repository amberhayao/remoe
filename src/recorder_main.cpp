#include "desktop_capture.h"
#include <windows.h>
#include "recorder_options.h"
#include "video_encoder.h"
#include <deque>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shlobj.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <string>
#include <stdexcept>
#include <algorithm>
#include <limits>

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
namespace {
namespace rec = remoe::recorder;
constexpr UINT Done = WM_APP + 1;
constexpr UINT Ready = WM_APP + 2;
constexpr UINT Fps = 60;
HWND window{}, button{}, statusText{};
HWND modeBox{}, description{}, outputPath{}, duration{}, display{}, openFolder{}, shortcutText{};
std::array<HWND, 6> ivfFields{};
std::thread worker;
std::atomic_bool stop{false};
bool active = false, closing = false, localMode = false, localReady = false;
Clock::time_point started;
Clock::time_point localDeadline;
std::filesystem::path folder, saved;
std::wstring failure, notice;

void check(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        char code[32];
        sprintf_s(code, " (0x%08lX)", static_cast<unsigned long>(hr));
        throw std::runtime_error(std::string(operation) + code);
    }
}

UINT primaryOutput() {
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    UINT index = 0;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o, ++index) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC desc{};
            check(output->GetDesc(&desc), "GetDesc");
            MONITORINFO info{sizeof(info)};
            if (GetMonitorInfoW(desc.Monitor, &info) && (info.dwFlags & MONITORINFOF_PRIMARY)) return index;
        }
    }
    throw std::runtime_error("No primary display found");
}

bool localDesktop() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0 ||
        session != WTSGetActiveConsoleSessionId() || GetSystemMetrics(SM_REMOTESESSION)) return false;
    USEROBJECTFLAGS flags{};
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr) ||
        !(flags.dwFlags & WSF_VISIBLE)) return false;
    const HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[32]{};
    const bool allowed = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), nullptr) &&
                         std::wstring_view(name) == L"Default";
    CloseDesktop(desktop);
    return allowed;
}

bool visibleIndicator(HWND hwnd) {
    DWORD cloaked = 0;
    return IsWindowVisible(hwnd) && !IsIconic(hwnd) &&
           SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && !cloaked;
}

struct FileHandle {
    HANDLE value;
    explicit FileHandle(HANDLE handle) : value(handle) {}
    ~FileHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
};

std::wstring fixedVolumePath(HANDLE file) {
    std::wstring path(32768, L'\0');
    const auto size = GetFinalPathNameByHandleW(file, path.data(), static_cast<DWORD>(path.size()),
                                                FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
    if (!size || size >= path.size()) throw std::runtime_error("Cannot resolve a fixed local output path");
    path.resize(size);
    const auto end = path.find(L'}');
    if (!path.starts_with(LR"(\\?\Volume{)") || end == path.npos || end + 1 >= path.size() ||
        path[end + 1] != L'\\' || GetDriveTypeW(path.substr(0, end + 2).c_str()) != DRIVE_FIXED) {
        throw std::runtime_error("IVF output must be on a fixed local volume");
    }
    return path;
}

// Resolve and verify by handle, and never overwrite an existing file.
std::wstring resolveIvfPath(const std::wstring& path) {
    if (GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) throw std::runtime_error("IVF output drive must be fixed and local");
    const auto slash = path.rfind(L'\\');
    const auto parent = path.substr(0, slash == 2 ? 3 : slash);
    const FileHandle dir(CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    auto resolved = fixedVolumePath(dir.value);
    if (resolved.back() != L'\\') resolved += L'\\';
    return resolved + path.substr(slash + 1);
}

class IvfOutput {
public:
    explicit IvfOutput(const std::wstring& path)
        : file_(CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE, 0, nullptr,
                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {
        if (file_.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot create a new IVF file (existing files are not overwritten)");
    }
    ~IvfOutput() {
        if (!complete_) {
            FILE_DISPOSITION_INFO remove{TRUE};
            SetFileInformationByHandle(file_.value, FileDispositionInfo, &remove, sizeof(remove));
        }
    }
    void verify(const std::wstring& resolved) const {
        const auto actual = fixedVolumePath(file_.value);
        if (GetFileType(file_.value) != FILE_TYPE_DISK ||
            CompareStringOrdinal(actual.c_str(), -1, resolved.c_str(), -1, TRUE) != CSTR_EQUAL) {
            throw std::runtime_error("IVF output location changed");
        }
    }
    void write(std::span<const std::uint8_t> bytes) const {
        DWORD written = 0;
        if (bytes.size() > std::numeric_limits<DWORD>::max() ||
            !WriteFile(file_.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
            written != bytes.size()) throw std::runtime_error("IVF write failed");
    }
    void finish(std::uint64_t frames) {
        LARGE_INTEGER offset{}; offset.QuadPart = rec::ivf_count_offset;
        if (!SetFilePointerEx(file_.value, offset, nullptr, FILE_BEGIN)) throw std::runtime_error("IVF seek failed");
        std::array<std::uint8_t, 4> count{}; rec::put_le(count, frames); write(count);
        if (!FlushFileBuffers(file_.value)) throw std::runtime_error("IVF flush failed");
        complete_ = true;
    }
private:
    FileHandle file_;
    bool complete_ = false;
};
std::filesystem::path findFfmpeg() {
    wchar_t executable[32768]{};
    GetModuleFileNameW(nullptr, executable, 32768);
    auto local = std::filesystem::path(executable).parent_path() / L"ffmpeg.exe";
    if (std::filesystem::exists(local)) return local;
    wchar_t found[32768]{};
    if (SearchPathW(nullptr, L"ffmpeg.exe", nullptr, 32768, found, nullptr)) return found;
    throw std::runtime_error("FFmpeg not found. Put ffmpeg.exe beside remoe_recorder.exe or add it to PATH.");
}

void remux(const std::filesystem::path& ffmpeg, const std::filesystem::path& ivf, const std::filesystem::path& mp4) {
    std::wstring command = L"\"" + ffmpeg.wstring() + L"\" -hide_banner -loglevel error -nostdin -n -i \"" +
        ivf.wstring() + L"\" -map 0:v:0 -c:v copy -an -movflags +faststart \"" + mp4.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(ffmpeg.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process)) throw std::runtime_error("Cannot start FFmpeg; original IVF recording preserved");
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(process.hProcess, &code); CloseHandle(process.hProcess);
    if (code != 0) throw std::runtime_error("MP4 remux failed; original IVF recording preserved beside the MP4");
}

std::wstring record(const std::filesystem::path& path, double seconds,
                    const rec::IvfOptions* local = nullptr, Clock::time_point deadline = {}) {
    std::filesystem::path ffmpeg, ivf;
    std::optional<IvfOutput> direct;
    struct ComScope { bool active = false; ~ComScope() { if (active) CoUninitialize(); } } com;
    if (local) {
        if (!localDesktop()) throw std::runtime_error("Local interactive desktop required");
        if (stop.load() || Clock::now() >= deadline) throw std::runtime_error("Recording stopped before the first frame");
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
        com.active = true;
        const auto resolved = resolveIvfPath(local->output);
        direct.emplace(resolved);
        direct->verify(resolved);
        if (stop.load() || Clock::now() >= deadline || !localDesktop())
            throw std::runtime_error("Recording stopped before the first frame");
    } else {
        ffmpeg = findFfmpeg();
        ivf = path; ivf.replace_extension(L".ivf");
        if (std::filesystem::exists(path) || std::filesystem::exists(ivf)) throw std::runtime_error("Output already exists");
    }
    using Policy = remoe::DesktopCapture::DesktopPolicy;
    remoe::DesktopCapture capture(local ? local->display : primaryOutput(), {}, {},
                                  local ? Policy::DefaultOnly : Policy::FollowInputDesktop);
    const auto sourceWidth = capture.width(), sourceHeight = capture.height();
    if (local && (!sourceWidth || !sourceHeight || sourceWidth > 65534 || sourceHeight > 65534))
        throw std::runtime_error("Invalid dimensions for IVF");
    const UINT width = (sourceWidth + 1) & ~1u, height = (sourceHeight + 1) & ~1u;
    const UINT fps = local ? rec::ivf_fps : Fps;
    auto encoder = remoe::create_preferred_av1_encoder(capture.device(), width, height, fps, 0,
        remoe::protocol::VideoRateControl::FixedQuality, 30);
    capture.use_device(encoder->device());
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width; desc.Height = height; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET; desc.MiscFlags = local ? 0 : D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    ComPtr<ID3D11Texture2D> cached, composed;
    check(capture.device()->CreateTexture2D(&desc, nullptr, &cached), "Create capture texture");
    ComPtr<IDXGISurface1> surface;
    std::ofstream output;
    if (!local) {
        check(capture.device()->CreateTexture2D(&desc, nullptr, &composed), "Create cursor texture");
        check(composed.As(&surface), "Cursor surface");
        output.open(ivf, std::ios::binary);
        output.exceptions(std::ios::badbit | std::ios::failbit);
    }
    auto write = [&](std::span<const std::uint8_t> bytes) {
        if (direct) direct->write(bytes);
        else output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    write(rec::ivf_header(width, height, fps));
    std::deque<UINT64> pending;
    UINT64 frames = 0, ticks = 0, repeats = 0;
    auto writePackets = [&](const std::vector<remoe::EncodedVideoFrame>& packets) {
        for (const auto& packet : packets) {
            if (pending.empty()) throw std::runtime_error("Unexpected AV1 frame without timestamp");
            if (local && (packet.data.empty() || (!frames && !packet.key_frame) ||
                          packet.data.size() > std::numeric_limits<std::uint32_t>::max()))
                throw std::runtime_error("Unexpected AV1 encoder output");
            write(rec::ivf_frame_header(static_cast<std::uint32_t>(packet.data.size()), pending.front()));
            pending.pop_front();
            write(packet.data); ++frames;
        }
    };
    timeBeginPeriod(1);
    struct Timer { ~Timer() { timeEndPeriod(1); } } timer;
    bool haveFrame = false;
    auto begin = Clock::now();
    const auto waiting = begin;
    UINT64 previousTick = 0;
    std::wstring interrupted;
    if (!local && window) PostMessageW(window, Ready, 0, 0);
    while (!stop.load()) {
        const bool initial = !haveFrame;
        if (local) {
            if (!localDesktop()) { interrupted = L"本机交互桌面不可用，已停止录制。"; break; }
            if (Clock::now() >= deadline) break;
            const auto result = capture.acquire_frame(cached.Get(), width, height,
                std::chrono::milliseconds(initial ? 16 : 0));
            if (result != remoe::CaptureResult::Frame && result != remoe::CaptureResult::NoFrame) {
                interrupted = L"显示输出不可用，已停止录制。"; break;
            }
            const auto now = Clock::now();
            if (!localDesktop()) { interrupted = L"本机交互桌面不可用，已停止录制。"; break; }
            if (stop.load() || now >= deadline) break;
            if (initial) {
                if (result == remoe::CaptureResult::NoFrame) {
                    if (now - waiting >= std::chrono::seconds(5)) throw std::runtime_error("No desktop frame received");
                    continue;
                }
                haveFrame = true;
                begin = now;
                PostMessageW(window, Ready, 0, 0);
            }
            // Keep the last image on idle desktops, but do not submit catch-up bursts.
            ticks = rec::ivf_tick(std::chrono::duration_cast<std::chrono::nanoseconds>(now - begin).count());
        } else if (initial) {
            haveFrame = capture.acquire(cached.Get(), width, height, std::chrono::milliseconds(10));
            if (!haveFrame) {
                if (Clock::now() - waiting > std::chrono::seconds(10)) throw std::runtime_error("No desktop frame received");
                continue;
            }
            begin = Clock::now();
        } else if (!capture.acquire(cached.Get(), width, height, std::chrono::milliseconds(0))) ++repeats;
        CURSORINFO cursor{sizeof(cursor)};
        if (!local) capture.context()->CopyResource(composed.Get(), cached.Get());
        if (!local && GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING)) {
            HDC dc{};
            check(surface->GetDC(FALSE, &dc), "Get cursor DC");
            ICONINFO icon{};
            if (GetIconInfo(cursor.hCursor, &icon)) {
                DrawIconEx(dc, cursor.ptScreenPos.x - capture.left() - static_cast<int>(icon.xHotspot),
                    cursor.ptScreenPos.y - capture.top() - static_cast<int>(icon.yHotspot), cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
                if (icon.hbmMask) DeleteObject(icon.hbmMask);
                if (icon.hbmColor) DeleteObject(icon.hbmColor);
            }
            check(surface->ReleaseDC(nullptr), "Release cursor DC");
        }
        auto* input = encoder->input_texture();
        if (local) {
            if (!input) throw std::runtime_error("AV1 encoder returned no input texture");
            if (stop.load() || Clock::now() >= deadline) { encoder->discard_input(); break; }
        }
        capture.copy_frame(local ? cached.Get() : composed.Get(), input);
        pending.push_back(ticks);
        const bool key = local ? initial || ticks / (fps * 2) != previousTick / (fps * 2) : ticks % (fps * 2) == 0;
        writePackets(encoder->encode(key));
        previousTick = ticks;
        ++ticks;
        const auto next = begin + std::chrono::nanoseconds(local ? rec::tick_deadline(ticks, fps) : ticks * 1000000000 / fps);
        std::this_thread::sleep_until(local ? std::min(deadline, next) : next);
        if (!local && seconds > 0 && ticks >= static_cast<UINT64>(seconds * fps)) break;
    }
    if (local) capture.release_duplication();
    if (!local || frames || !pending.empty()) writePackets(encoder->drain());
    if (!pending.empty()) throw std::runtime_error(local ? "Encoder did not drain all frames" :
                                                           "Encoder did not drain all frames; IVF preserved");
    if (direct) {
        if (!frames) throw std::runtime_error("Recording stopped before the first frame");
        direct->finish(frames);
        return interrupted;
    }
    std::array<std::uint8_t, 4> count{}; rec::put_le(count, frames);
    output.seekp(rec::ivf_count_offset); write(count); output.close();
    const double elapsed = std::chrono::duration<double>(Clock::now() - begin).count();
    std::ofstream log(path.wstring() + L".log");
    log << "encoder=" << encoder->name() << "\ncodec=AV1\nrate_control=FixedQuality\nquality=30\nfps=60\nwidth="
        << width << "\nheight=" << height << "\nframes=" << frames << "\ncapture_repeats=" << repeats
        << "\nelapsed_seconds=" << elapsed << "\nprocessing_fps=" << (elapsed > 0 ? frames / elapsed : 0) << '\n';
    if (!frames) throw std::runtime_error("Recording stopped before the first frame");
    encoder.reset();
    remux(ffmpeg, ivf, path);
    std::filesystem::remove(ivf);
    return {};
}

constexpr const wchar_t* IvfUsage =
    LR"(remoe_recorder --output C:\Videos\capture.ivf --seconds 30 [--display 0])" L"\n"
    L"AV1 / IVF · 仅视频 · 固定本地驱动器上的新 .ivf 文件 · 1–300 秒\n"
    L"请选择 DXGI 显示输出编号（0–127），然后在窗口中手动开始。";

std::wstring windowText(HWND control) {
    std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
    return text;
}

void updateMode() {
    localMode = SendMessageW(modeBox, CB_GETCURSEL, 0, 0) == 1;
    for (const auto field : ivfFields) ShowWindow(field, localMode ? SW_SHOW : SW_HIDE);
    ShowWindow(openFolder, localMode ? SW_HIDE : SW_SHOW);
    SetWindowPos(window, localMode ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
    SetWindowTextW(description, localMode ? L"本机选屏 · 30 帧 · AV1 · 固定质量 30 · IVF" :
                                            L"主屏幕全屏 · 60 帧 · AV1 · 固定质量 30 · MP4");
    SetWindowTextW(statusText, localMode ? L"等待手动确认，尚未开始录制。" : L"准备就绪，无需设置。");
    UnregisterHotKey(window, 1);
    const wchar_t* shortcut = L"仅本机手动开始；隐藏、最小化或到时自动停止。";
    if (!localMode) {
        shortcut = L"快捷键被占用，请使用按钮开始 / 停止。";
        if (RegisterHotKey(window, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'R'))
            shortcut = L"Ctrl + Alt + R 开始 / 停止；关闭窗口也会保存。";
        else if (RegisterHotKey(window, 1, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F9))
            shortcut = L"Ctrl + Shift + F9 开始 / 停止；关闭窗口也会保存。";
    }
    SetWindowTextW(shortcutText, shortcut);
}

void toggle() {
    if (active) {
        stop = true;
        EnableWindow(button, FALSE);
        SetWindowTextW(statusText, localMode ? L"正在停止并保存 IVF…" : L"正在保存 MP4，请稍候…");
        return;
    }
    std::optional<rec::IvfOptions> local;
    if (localMode) {
        if (GetForegroundWindow() != window || !visibleIndicator(window) || !localDesktop()) {
            SetWindowTextW(statusText, L"请在本机交互桌面中手动开始。未开始录制。");
            return;
        }
        const auto file = windowText(outputPath), seconds = windowText(duration), index = windowText(display);
        const std::wstring_view args[]{L"--output", file, L"--seconds", seconds, L"--display", index};
        auto parsed = rec::parse_launch(args);
        if (parsed.mode != rec::Launch::IvfWindow) {
            MessageBoxW(window, IvfUsage, L"IVF 录像参数无效", MB_OK | MB_ICONWARNING);
            return;
        }
        local = std::move(parsed.ivf);
        saved = local->output;
        localDeadline = Clock::now() + std::chrono::seconds(local->seconds);
        if (!SetTimer(window, 1, 100, nullptr)) {
            SetWindowTextW(statusText, L"无法启用录制状态显示，未开始录制。");
            return;
        }
    } else {
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        if (error) { SetWindowTextW(statusText, L"无法创建保存文件夹，未开始录制。"); return; }
        SYSTEMTIME time{}; GetLocalTime(&time);
        wchar_t name[100];
        swprintf_s(name, L"录屏_%04u%02u%02u_%02u%02u%02u_%03u.mp4", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
        saved = folder / name;
        SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE);
    }
    failure.clear(); notice.clear(); stop = false; active = true; localReady = false; started = Clock::now();
    EnableWindow(modeBox, FALSE);
    for (const auto field : ivfFields) EnableWindow(field, FALSE);
    SetWindowTextW(button, L"停止并保存");
    SetWindowTextW(statusText, L"正在初始化录制…");
    try {
        worker = std::thread([local = std::move(local), deadline = localDeadline] {
            try { notice = record(saved, 0, local ? &*local : nullptr, deadline); }
            catch (const std::exception& e) { const std::string s = e.what(); failure.assign(s.begin(), s.end()); }
            PostMessageW(window, Done, 0, 0);
        });
    } catch (const std::system_error&) {
        active = false; KillTimer(window, 1);
        EnableWindow(modeBox, TRUE);
        for (const auto field : ivfFields) EnableWindow(field, TRUE);
        SetWindowDisplayAffinity(window, WDA_NONE);
        SetWindowTextW(button, L"开始录制");
        SetWindowTextW(statusText, L"无法启动录制，尚未开始录制。");
    }
}

LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_COMMAND:
        if (LOWORD(wp) == 1 && (!active || !stop.load()) &&
            (!localMode || (HIWORD(wp) == BN_CLICKED && reinterpret_cast<HWND>(lp) == button))) toggle();
        if (LOWORD(wp) == 2 && !localMode) {
            std::error_code error;
            std::filesystem::create_directories(folder, error);
            if (!error) ShellExecuteW(hwnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        if (LOWORD(wp) == 3 && HIWORD(wp) == CBN_SELCHANGE && !active) updateMode();
        return 0;
    case WM_HOTKEY: if (!localMode && (!active || !stop.load())) toggle(); return 0;
    case Ready:
        started = Clock::now();
        if (localMode) localReady = true;
        else SetTimer(hwnd, 1, 250, nullptr);
        return 0;
    case WM_TIMER:
        if (active && !stop.load()) {
            if (localMode && (!visibleIndicator(hwnd) || Clock::now() >= localDeadline)) { toggle(); return 0; }
            if (localMode && !localReady) return 0;
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - started).count();
            wchar_t text[100]; swprintf_s(text, L"● 正在录制  %02lld:%02lld   ·   无声音", seconds / 60, seconds % 60);
            SetWindowTextW(statusText, text);
        }
        return 0;
    case Done:
        worker.join(); active = false; KillTimer(hwnd, 1);
        SetWindowDisplayAffinity(hwnd, WDA_NONE);
        EnableWindow(modeBox, TRUE);
        for (const auto field : ivfFields) EnableWindow(field, TRUE);
        EnableWindow(button, TRUE); SetWindowTextW(button, L"开始录制");
        if (failure.empty()) SetWindowTextW(statusText, (L"已保存：" + saved.filename().wstring() + L" " + notice).c_str());
        else { SetWindowTextW(statusText, L"录制未完成，请查看错误信息。"); MessageBoxW(hwnd, failure.c_str(), L"录制失败", MB_OK | MB_ICONERROR); }
        if (closing) DestroyWindow(hwnd);
        return 0;
    case WM_SHOWWINDOW:
    case WM_SIZE:
    case WM_DISPLAYCHANGE:
        if (localMode && active && !stop.load() && (message == WM_DISPLAYCHANGE ||
            (message == WM_SHOWWINDOW && !wp) || (message == WM_SIZE && wp == SIZE_MINIMIZED))) toggle();
        break;
    case WM_CLOSE:
        if (active) { closing = true; if (!stop.load()) toggle(); }
        else DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY: UnregisterHotKey(hwnd, 1); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    try {
        int argc{}; auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        struct Args { LPWSTR* p; ~Args() { LocalFree(p); } } args{argv};
        if (!argv) throw std::runtime_error("Cannot parse command line");
        std::vector<std::wstring_view> switches;
        for (int i = 1; i < argc; ++i) switches.emplace_back(argv[i]);
        const auto launch = rec::parse_launch(switches);
        if (launch.mode == rec::Launch::Mp4Timed) {
            const double seconds = std::stod(argv[2]);
            if (!(seconds > 0 && seconds <= 86400)) throw std::runtime_error("Invalid duration");
            record(std::filesystem::absolute(argv[3]), seconds);
            return 0;
        }
        if (launch.mode == rec::Launch::Help || launch.mode == rec::Launch::Invalid) {
            MessageBoxW(nullptr, IvfUsage, L"remoe 本地 IVF 录像 · 用法", MB_OK | MB_ICONINFORMATION);
            return launch.mode == rec::Launch::Help ? 0 : 2;
        }
        PWSTR videos{};
        check(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos), "Videos folder");
        folder = std::filesystem::path(videos) / L"remoe 录屏";
        CoTaskMemFree(videos);
        if (launch.mode == rec::Launch::Mp4Window) std::filesystem::create_directories(folder);
        WNDCLASSW wc{}; wc.lpfnWndProc = proc; wc.hInstance = instance;
        wc.lpszClassName = L"RemoeRecorder"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
        if (!RegisterClassW(&wc)) throw std::runtime_error("RegisterClass failed");
        const UINT dpi = GetDpiForSystem();
        auto scale = [dpi](int x) { return MulDiv(x, dpi, 96); };
        RECT rect{0, 0, scale(480), scale(292)};
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        AdjustWindowRectExForDpi(&rect, style, FALSE, 0, dpi);
        window = CreateWindowW(wc.lpszClassName, L"remoe 全屏录制", style, CW_USEDEFAULT, CW_USEDEFAULT,
            rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance, nullptr);
        if (!window) throw std::runtime_error("CreateWindow failed");
        HFONT font = CreateFontW(-scale(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        auto control = [&](const wchar_t* cls, const wchar_t* text, DWORD extra, int x, int y, int w, int h, int id) {
            HWND c = CreateWindowW(cls, text, WS_CHILD | WS_VISIBLE | extra, scale(x), scale(y), scale(w), scale(h), window,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (!c) throw std::runtime_error("Create recorder control failed");
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE); return c;
        };
        modeBox = control(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 20, 14, 440, 100, 3);
        SendMessageW(modeBox, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"主屏幕 · MP4"));
        SendMessageW(modeBox, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"指定显示输出 · 本地 IVF"));
        SendMessageW(modeBox, CB_SETCURSEL, launch.mode == rec::Launch::IvfWindow ? 1 : 0, 0);
        description = control(L"STATIC", L"", 0, 20, 48, 440, 24, 0);
        ivfFields[0] = control(L"STATIC", L"新 .ivf 文件", 0, 20, 80, 95, 24, 0);
        outputPath = ivfFields[1] = control(L"EDIT", launch.ivf.output.c_str(),
            WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 115, 78, 345, 26, 0);
        SendMessageW(outputPath, EM_SETLIMITTEXT, 259, 0);
        ivfFields[2] = control(L"STATIC", L"时长（秒）", 0, 20, 114, 95, 24, 0);
        duration = ivfFields[3] = control(L"EDIT", std::to_wstring(launch.ivf.seconds ? launch.ivf.seconds : 30).c_str(),
            WS_TABSTOP | WS_BORDER | ES_NUMBER, 115, 112, 60, 26, 0);
        ivfFields[4] = control(L"STATIC", L"DXGI 输出编号", 0, 208, 114, 115, 24, 0);
        display = ivfFields[5] = control(L"EDIT", std::to_wstring(launch.ivf.display).c_str(),
            WS_TABSTOP | WS_BORDER | ES_NUMBER, 330, 112, 60, 26, 0);
        statusText = control(L"STATIC", L"", SS_NOPREFIX, 20, 146, 440, 44, 0);
        button = control(L"BUTTON", L"开始录制", WS_TABSTOP | BS_DEFPUSHBUTTON, 20, 196, 210, 42, 1);
        openFolder = control(L"BUTTON", L"打开保存文件夹", WS_TABSTOP, 246, 196, 214, 42, 2);
        shortcutText = control(L"STATIC", L"", 0, 20, 254, 440, 26, 0);
        updateMode();
        ShowWindow(window, show);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        DeleteObject(font);
        return 0;
    } catch (const std::exception& e) {
        std::ofstream("remoe-recorder-error.log") << e.what();
        // Automated smoke mode reports failure by exit code and log, without a modal dialog.
        if (wcsstr(GetCommandLineW(), L"--record-seconds") == nullptr) MessageBoxA(nullptr, e.what(), "remoe recorder", MB_OK | MB_ICONERROR);
        return 1;
    }
}
