#include "video_window.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <chrono>
#include <atomic>

namespace remoe {
struct VideoWindowLifecycleTest {
    static std::unique_ptr<VideoWindow> create() {
        // Exercise the production WndProc, message loop, request_close and
        // destructor with an invisible HWND, without Intel/D3D initialization.
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = VideoWindow::window_proc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"RemoeVideoWindowLifecycleTest";
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            throw std::runtime_error("test window registration failed");
        }
        auto result = std::unique_ptr<VideoWindow>(new VideoWindow());
        result->window_ = CreateWindowExW(0, cls.lpszClassName, L"hidden lifecycle regression",
            WS_OVERLAPPEDWINDOW, 0, 0, 320, 240, nullptr, nullptr, cls.hInstance, result.get());
        if (!result->window_) throw std::runtime_error("hidden test window creation failed");
        return result;
    }
    static HWND hwnd(const VideoWindow& window) { return window.window_; }
};
}
namespace {
bool timer_fired = false;
void CALLBACK close_after_tick(HWND window, UINT, UINT_PTR timer, DWORD) {
    timer_fired = true;
    KillTimer(window, timer);
    PostMessageW(window, WM_CLOSE, 0, 0);
}
void assert_no_quit() {
    MSG message{};
    if (PeekMessageW(&message, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE)) {
        throw std::runtime_error("Playback window left WM_QUIT in reusable session thread");
    }
}
}
int main() {
    try {
        // SendMessage dispatches WM_CLOSE inside GetMessage, without returning a
        // queued MSG. Merely clearing running_ cannot release that blocking call.
        // The rescue wake bounds the pre-fix failure rather than hanging CTest.
        {
            auto window = remoe::VideoWindowLifecycleTest::create();
            const HWND hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            const DWORD owner = GetCurrentThreadId();
            MSG stale{};
            while (PeekMessageW(&stale, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&stale); DispatchMessageW(&stale);
            }
            std::atomic_bool finished{false}, rescued{false};
            std::thread closer([hwnd] {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
            });
            std::thread watchdog([&] {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                while (!finished.load() && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (!finished.load()) {
                    rescued = true;
                    PostThreadMessageW(owner, WM_NULL, 0, 0);
                }
            });
            const int result = window->message_loop();
            finished = true;
            closer.join(); watchdog.join();
            if (result != 0 || IsWindow(hwnd) || rescued.load()) {
                throw std::runtime_error("Synchronous WM_CLOSE destroyed HWND but GetMessage needed an external wake");
            }
            assert_no_quit();
        }
        for (int round = 0; round < 10; ++round) {
            auto window = remoe::VideoWindowLifecycleTest::create();
            const HWND hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            timer_fired = false;
            if (!SetTimer(hwnd, 999, 30, close_after_tick)) throw std::runtime_error("SetTimer failed");
            const int result = window->message_loop();
            if (result != 0 || !timer_fired || IsWindow(hwnd)) {
                throw std::runtime_error("Reused thread exited new playback before its own close event");
            }
            assert_no_quit();
            window.reset();
            assert_no_quit();
        }
        // Remote disconnect before entering the loop must consume its WM_CLOSE,
        // not skip pumping and leave a stale close for a later reused thread.
        {
            auto window = remoe::VideoWindowLifecycleTest::create();
            const HWND hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            window->request_close();
            if (window->message_loop() != 0 || IsWindow(hwnd)) {
                throw std::runtime_error("Early request_close did not destroy its own window");
            }
        }
        assert_no_quit();
        // Setup/decoder failures can destroy a window without entering its loop.
        remoe::VideoWindowLifecycleTest::create().reset();
        assert_no_quit();
        std::cout << "10 same-thread playback closes/reopens and early-close/destructor paths passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
