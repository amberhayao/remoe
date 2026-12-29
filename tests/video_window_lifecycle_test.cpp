#include "video_window.h"
#include "client_input_sender.h"
#include <future>
#include <vector>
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
        result->video_width_ = 320;
        result->video_height_ = 240;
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
        {
            auto window = remoe::VideoWindowLifecycleTest::create();
            const HWND hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            int clicks = 0;
            window->set_download_callback([&](HWND owner, bool clicked) {
                if (owner == hwnd && clicked) ++clicks;
                return L"download";
            });
            const UINT command = GetMenuItemID(GetMenu(hwnd), 0);
            SendMessageW(hwnd, WM_COMMAND, command, 0);
            SendMessageW(hwnd, WM_TIMER, 1, 0);
            if (clicks != 1) throw std::runtime_error("Download menu command not dispatched exactly once");
        }
        // Reuse the HWND, not the old session callbacks or download menu.
        {
            auto window = remoe::VideoWindowLifecycleTest::create();
            const auto hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            window->set_download_callback({});
            if (GetMenu(hwnd)) throw std::runtime_error("Unnegotiated session displayed a download menu");
            int old_events = 0, new_events = 0, old_downloads = 0, new_downloads = 0;
            window->set_input_callback([&](const auto&) { ++old_events; return true; });
            window->set_download_callback([&](HWND, bool clicked) {
                if (clicked) ++old_downloads;
                return L"old session";
            });
            const UINT command = GetMenuItemID(GetMenu(hwnd), 0);
            SendMessageW(hwnd, WM_KEYDOWN, 'A', 0x1e0001);
            window->request_reconnect();
            if (window->message_loop() || !window->reconnect_requested() || !IsWindow(hwnd) || GetMenu(hwnd))
                throw std::runtime_error("Reconnect destroyed the HWND or kept the stale download menu");
            window->detach_session();
            PostMessageW(hwnd, WM_COMMAND, command, 0);
            PostMessageW(hwnd, WM_KEYDOWN, 'B', 0x300001);
            if (!window->wait_for_reconnect(0)) throw std::runtime_error("Reconnect was cancelled");
            window->set_input_callback([&](const auto&) { ++new_events; return true; });
            window->set_download_callback([&](HWND, bool clicked) {
                if (clicked) ++new_downloads;
                return L"new session";
            });
            window->resume_playback();
            SendMessageW(hwnd, WM_COMMAND, command, 0);
            SendMessageW(hwnd, WM_KEYDOWN, 'C', 0x2e0001);
            window->notify_first_frame();
            PostMessageW(hwnd, WM_COMMAND, command, 0);
            PostMessageW(hwnd, WM_KEYDOWN, 'D', 0x200001);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            if (window->message_loop() || window->reconnect_requested() || IsWindow(hwnd) ||
                old_events != 1 || old_downloads != 0 || new_events != 2 || new_downloads != 1)
                throw std::runtime_error("Reconnect leaked old input, lost key release or used an old callback");
            assert_no_quit();
        }
        {
            auto window = remoe::VideoWindowLifecycleTest::create();
            const auto hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            window->request_reconnect();
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            if (window->message_loop() || window->wait_for_reconnect(1000) || IsWindow(hwnd))
                throw std::runtime_error("Closing during retry failed to cancel reconnect");
            assert_no_quit();
        }
        // A blocked network send must not keep the playback thread from
        // processing WM_CLOSE or delivering the final key release.
        {
            using namespace std::chrono_literals;
            using namespace remoe::protocol;
            std::promise<void> sending, unblock;
            auto gate = unblock.get_future();
            bool timed_out = false;
            std::vector<InputEvent> received;
            remoe::ClientInputSender input([&](const InputEvent& event) {
                received.push_back(event);
                if (received.size() == 1) {
                    sending.set_value();
                    timed_out = gate.wait_for(3s) != std::future_status::ready;
                }
                return true;
            });
            auto window = remoe::VideoWindowLifecycleTest::create();
            const auto hwnd = remoe::VideoWindowLifecycleTest::hwnd(*window);
            window->set_input_callback([&](const auto& event) { return input.post(event); });
            SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(150, 90));
            if (sending.get_future().wait_for(1s) != std::future_status::ready)
                throw std::runtime_error("Mouse move never reached sender");
            PostMessageW(hwnd, WM_KEYDOWN, 'A', 0x1e0001);
            window->request_close();
            const int result = window->message_loop();
            unblock.set_value();
            input.stop(true);
            if (result || timed_out || IsWindow(hwnd) || received.size() != 3 ||
                received[0].type != InputType::MouseMove || received[1].type != InputType::Keyboard ||
                received[1].flags || received[2].type != InputType::Keyboard ||
                !(received[2].flags & kInputRelease) || received[2].value1 != 0x1e)
                throw std::runtime_error("Blocked sender stalled window or lost key release");
            assert_no_quit();
        }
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
