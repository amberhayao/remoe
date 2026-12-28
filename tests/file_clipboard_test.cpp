#include "file_clipboard.h"
#include "file_download.h"
#include <Windows.h>
#include <iostream>
#include <stdexcept>
#include <iterator>
#include <algorithm>
#include <future>
#include <thread>
using namespace remoe;
void check(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
void test_download_failures(const std::filesystem::path& root) {
    using namespace remoe::download;
    const auto folder = root / "manual";
    std::filesystem::create_directory(folder);
    const auto path = folder / "result.bin";
    const auto choose = [&](const auto&, auto) { return path; };
    Client client;
    const std::uint8_t name[] = {'a'};
    for (int scenario = 0; scenario < 7; ++scenario) {
        client.update(true, choose);
        const auto request = client.take_command();
        check(request && request->kind == Request, "missing download request");
        const auto id = request->id;
        client.receive({.kind = Picking, .id = id}, {});
        client.receive({.kind = Offer, .id = id, .size = 2, .payload_size = 1}, name);
        check(!client.take_command() && std::filesystem::is_empty(folder), "saved without approval");
        if (scenario == 0) std::ofstream(path) << "original";
        client.update(false, choose);
        const auto command = client.take_command();
        if (scenario == 0) {
            check(command && command->kind == Cancel && std::filesystem::file_size(path) == 8, "existing file overwritten");
            std::filesystem::remove(path);
            continue;
        }
        check(command && command->kind == Accept, "download not accepted");
        client.receive({.kind = Data, .id = id, .size = 2, .payload_size = 1}, name);
        check(!std::filesystem::exists(path), "partial file published");
        if (scenario == 1) client.disconnect();
        if (scenario == 2) client.update(true, choose);
        if (scenario == 3) client.receive({.kind = End, .id = id, .size = 2, .offset = 1}, {});
        if (scenario == 4) client.receive({.kind = Data, .id = id, .size = 2, .payload_size = 1}, name);
        if (scenario == 5) client.receive({.kind = Failed, .id = id}, {});
        if (scenario == 6) {
            std::ofstream(path) << "race";
            client.receive({.kind = Data, .id = id, .size = 2, .offset = 1, .payload_size = 1}, name);
            client.receive({.kind = End, .id = id, .size = 2, .offset = 2}, {});
            check(std::filesystem::file_size(path) == 4, "overwrote concurrent file");
            std::filesystem::remove(path);
        }
        check(std::filesystem::is_empty(folder), "download left partial data");
    }
    Host host;
    bool opened = false;
    const auto denied = [&](bool available) {
        host.serve([&](auto&, const auto&) { opened = true; }, [](auto) { return true; },
                   [] { return 0; }, [&] { return available; });
    };
    host.control({.kind = Request, .id = 1, .payload_size = 1}, sizeof(Header) + 1);
    denied(true);
    host.control({.kind = Request, .id = 2}, sizeof(Header));
    denied(false);
    check(!opened, "unexpected picker on invalid request or locked desktop");
}
int main(int argc, char**) {
    // Separate window station: never overwrite the user's real clipboard.
    HWINSTA isolated_station = nullptr;
    HDESK isolated_desktop = nullptr;
    if (argc > 1) {
        isolated_station = CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
        if (!isolated_station || !SetProcessWindowStation(isolated_station)) {
            std::cout << "SKIP private clipboard station unavailable\n"; return 77;
        }
        isolated_desktop = CreateDesktopW(L"clipboard-test", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        if (!isolated_desktop || !SetThreadDesktop(isolated_desktop)) {
            std::cout << "SKIP private clipboard desktop unavailable\n"; return 77;
        }
    }
    try {
        for (auto n : {"../a", "a/b", "CON.txt", "com1", "LPT9.bin", "x:ads", "a.", "a ", "", ".", ".."})
            check(!safe_clipboard_filename(n), "unsafe filename accepted");
        check(safe_clipboard_filename("中文-🚀.bin"), "unicode filename rejected");
        const auto root = std::filesystem::temp_directory_path() / ("remoe-file-test-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directory(root);
        test_download_failures(root);
        for (std::size_t size : {0u, 1u, 16384u, 50003u}) {
            const auto source = root / "sample.bin";
            std::vector<std::uint8_t> data(size);
            for (std::size_t i = 0; i < size; ++i) data[i] = static_cast<std::uint8_t>(i * 31);
            { std::ofstream f(source, std::ios::binary); f.write(reinterpret_cast<const char*>(data.data()), data.size()); }
            std::vector<std::string> trace;
            const FileClipboardLog log = [&](std::string_view line) { trace.emplace_back(line); };
            const auto stage = [&](std::string_view label) {
                return std::find_if(trace.begin(), trace.end(), [&](const auto& line) { return line.find(label) != std::string::npos; });
            };
            FileClipboardTransfer sender(log), receiver(log);
            std::optional<std::filesystem::path> result;
            sender.offer(source);
            int sent = 0;
            const auto deliver = [&](auto bytes) { ++sent; if (auto p = receiver.receive(bytes)) result = p; return true; };
            check(sender.pump(deliver, 300 * 1024) && !sent, "backpressure ignored");
            for (int i = 0; i < 16; ++i) check(sender.pump(deliver, 0), "send failed");
            check(result.has_value(), "transfer not completed");
            std::ifstream f(*result, std::ios::binary);
            const std::vector<std::uint8_t> actual((std::istreambuf_iterator<char>(f)), {});
            check(actual == data, "file bytes differ"); f.close();
            if (argc > 1) {
                if (!write_clipboard_file(*result, log, {.id = 1, .size = size})) {
                    if (!trace.empty()) std::cerr << trace.back() << '\n';
                    check(false, "CF_HDROP write failed");
                }
                check(read_clipboard_file(log) == result, "CF_HDROP roundtrip failed");
                check(stage("publish_ok id=1") != trace.end() && stage("capture_read") != trace.end(), "missing clipboard diagnostics");
                if (size == 1) {
                    std::promise<bool> ready;
                    std::promise<void> release;
                    auto hold = release.get_future();
                    std::thread blocker([&] {
                        const HWND owner = SetThreadDesktop(isolated_desktop) ? CreateWindowExW(0, L"STATIC", L"test-blocker", 0,
                            0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr) : nullptr;
                        const bool locked = owner && OpenClipboard(owner);
                        ready.set_value(locked);
                        if (locked) { hold.wait(); CloseClipboard(); }
                        if (owner) DestroyWindow(owner);
                    });
                    const bool locked = ready.get_future().get();
                    const bool busy_read = read_clipboard_file(log).has_value();
                    const bool busy_write = write_clipboard_file(*result, log, {.id = 1, .size = size});
                    release.set_value(); blocker.join();
                    check(locked && !busy_read && !busy_write, "clipboard contention not reproduced");
                    check(stage("capture_open_failed") != trace.end() && stage("publish_open_failed id=1") != trace.end(), "missing busy diagnostics");
                }
            }
            check(stage("tx_begin_queued id=1") != trace.end() && stage("rx_begin id=1") != trace.end() &&
                  stage("tx_end_queued id=1") != trace.end() && stage("rx_saved id=1") != trace.end(), "missing transfer milestones");
            check(stage("sample.bin") == trace.end(), "private filename leaked into diagnostics");
            std::filesystem::remove_all(result->parent_path());
        }
        FileClipboardTransfer receiver;
        FileClipboardHeader h; h.id = 1; h.kind = 1; h.size = 2;
        const std::string name = "valid.bin";
        receiver.receive(make_file_clipboard_message(h, {reinterpret_cast<const std::uint8_t*>(name.data()), name.size()}));
        h.kind = 3; h.offset = 1;
        check(!receiver.receive(make_file_clipboard_message(h)), "incomplete file accepted");
        h.kind = 1; h.offset = 0; h.size = kMaxClipboardFileSize + 1;
        check(!receiver.receive(make_file_clipboard_message(h)), "oversized file accepted");
        std::filesystem::remove_all(root);
        std::cout << "file clipboard tests passed\n"; return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
