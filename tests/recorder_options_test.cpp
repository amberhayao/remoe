#include "recorder_options.h"

#include <initializer_list>
#include <iostream>

namespace rec = remoe::recorder;

int main() {
    unsigned count = 0, failures = 0;
    const auto check = [&](bool condition, const char* name) {
        ++count;
        if (!condition) { ++failures; std::cerr << "FAIL: " << name << '\n'; }
    };
    const auto parse = [](std::initializer_list<std::wstring_view> args) {
        return rec::parse_launch({args.begin(), args.size()});
    };
    const auto reject = [&](std::initializer_list<std::wstring_view> args, const char* name) {
        check(parse(args).mode == rec::Launch::Invalid, name);
    };
    using rec::Launch;
    check(parse({}).mode == Launch::Mp4Window, "no arguments keep the author MP4 window");
    check(parse({L"--record-seconds", L"1.5", L"legacy.mp4"}).mode == Launch::Mp4Timed, "timed MP4 still routes unchanged");
    check(parse({L"--help"}).mode == Launch::Help, "help cannot start a recording");
    const auto defaults = parse({L"--output", LR"(c:/素材/a.IVF)", L"--seconds", L"1"});
    check(defaults.mode == Launch::IvfWindow && defaults.ivf.output == LR"(C:\素材\a.IVF)" &&
          defaults.ivf.seconds == 1 && defaults.ivf.display == 0, "IVF opens confirmation UI, default display and Unicode path");
    const auto selected = parse({L"--display", L"127", L"--seconds", L"300", L"--output", LR"(D:\a.ivf)"});
    check(selected.mode == Launch::IvfWindow && selected.ivf.display == 127 && selected.ivf.seconds == 300,
          "display and duration upper bounds");
    reject({L"--output", LR"(C:\a.ivf)"}, "missing duration");
    reject({L"--seconds", L"30"}, "missing output");
    reject({L"--output"}, "missing value");
    for (const auto time : {L"0", L"301", L"-1", L"1.5", L"30s", L"99999999"})
        reject({L"--output", LR"(C:\a.ivf)", L"--seconds", time}, "invalid duration");
    reject({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--display", L"128"}, "display overflow");
    reject({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--display", L"0", L"--display", L"1"}, "repeated display zero");
    reject({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--seconds", L"31"}, "repeated duration");
    reject({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--quiet", L"1"}, "no unattended IVF switch");
    for (const auto path : {LR"(a.ivf)", LR"(C:a.ivf)", LR"(\\host\share\a.ivf)", LR"(\\?\C:\a.ivf)",
                            LR"(C:\dir\..\a.ivf)", LR"(C:\dir.\a.ivf)", LR"(C:\a:stream.ivf)", LR"(C:\NUL.ivf)",
                            LR"(C:\lpt².tmp.ivf)", LR"(C:\a?.ivf)", LR"(C:\a.mp4)", LR"(C:\.ivf)"})
        reject({L"--output", path, L"--seconds", L"30"}, "invalid local IVF path");
    constexpr std::array<std::uint8_t, 32> header{
        'D', 'K', 'I', 'F', 0, 0, 32, 0, 'A', 'V', '0', '1', 128, 7, 56, 4,
        30, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    check(rec::ivf_header(1920, 1080, 30) == header, "AV01 IVF layout and 30 Hz timebase");
    const auto mp4Intermediate = rec::ivf_header(1920, 1080, 60);
    check(mp4Intermediate[16] == 60 && rec::ivf_count_offset == 24, "MP4 intermediate keeps the 60 Hz IVF header");
    constexpr std::array<std::uint8_t, 12> frame{0x78, 0x56, 0x34, 0x12, 0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01};
    check(rec::ivf_frame_header(0x12345678, 0x0123456789abcdefu) == frame, "64-bit IVF timestamp");
    check(rec::ivf_tick(rec::tick_deadline(1, 30) - 1) == 0 && rec::ivf_tick(rec::tick_deadline(1, 30)) == 1,
          "first tick uses a ceiling deadline, not a duplicate tick");
    check(rec::ivf_tick(120000000) == 3, "an interval missed by a slow encoder is skipped");
    std::cout << count - failures << '/' << count << " recorder checks passed\n";
    return failures ? 1 : 0;
}
