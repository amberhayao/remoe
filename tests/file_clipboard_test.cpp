#include "file_clipboard.h"
#include <Windows.h>
#include <iostream>
#include <stdexcept>
#include <iterator>
using namespace remoe;
void check(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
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
        for (std::size_t size : {0u, 1u, 16384u, 50003u}) {
            const auto source = root / "sample.bin";
            std::vector<std::uint8_t> data(size);
            for (std::size_t i = 0; i < size; ++i) data[i] = static_cast<std::uint8_t>(i * 31);
            { std::ofstream f(source, std::ios::binary); f.write(reinterpret_cast<const char*>(data.data()), data.size()); }
            FileClipboardTransfer sender, receiver;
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
                check(write_clipboard_file(*result), "CF_HDROP write failed");
                check(read_clipboard_file() == result, "CF_HDROP roundtrip failed");
            }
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
