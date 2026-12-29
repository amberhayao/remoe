#include "recorder_options.h"

#include <array>
#include <initializer_list>
#include <iostream>
#include <string_view>

namespace rec = remoe::recorder;

int main() {
    int count = 0, failed = 0;
    const auto check = [&](bool ok, const char* label) {
        ++count;
        if (!ok) { ++failed; std::cerr << "FAIL: " << label << '\n'; }
    };
    const auto parse = [](std::initializer_list<std::wstring_view> args) {
        return rec::parse({args.begin(), args.size()});
    };
    const auto rejects = [&](std::initializer_list<std::wstring_view> args, const char* label) {
        const auto result = parse(args);
        check(result.action == rec::Action::Error && result.options.output.empty() &&
              result.options.seconds == 0 && !result.error.empty(), label);
    };
    check(parse({}).action == rec::Action::Help, "no args cannot begin recording");
    check(parse({L"--help"}).action == rec::Action::Help, "help cannot begin recording");
    const auto min = parse({L"--seconds", L"1", L"--output", LR"(c:/素材/a.IVF)"});
    check(min.action == rec::Action::Confirm && min.options.output == LR"(C:\素材\a.IVF)" &&
          min.options.seconds == 1 && min.options.display_index == 0, "minimum, Unicode, normalization");
    const auto max = parse({L"--output", LR"(D:\capture.ivf)", L"--display", L"127", L"--seconds", L"300"});
    check(max.action == rec::Action::Confirm && max.options.seconds == rec::kMaxSeconds &&
          max.options.display_index == rec::kMaxDisplayIndex, "maximum duration and output index");
    rejects({L"--output", LR"(C:\a.ivf)"}, "no duration");
    rejects({L"--seconds", L"30"}, "no output");
    rejects({L"--seconds"}, "missing value");
    rejects({L"--seconds", L"0", L"--output", LR"(C:\a.ivf)"}, "unbounded zero rejected");
    rejects({L"--seconds", L"301", L"--output", LR"(C:\a.ivf)"}, "upper duration bound");
    rejects({L"--seconds", L"-1", L"--output", LR"(C:\a.ivf)"}, "negative duration");
    rejects({L"--seconds", L"1.5", L"--output", LR"(C:\a.ivf)"}, "fractional duration");
    rejects({L"--seconds", L"1s", L"--output", LR"(C:\a.ivf)"}, "duration suffix");
    rejects({L"--seconds", L"99999999999", L"--output", LR"(C:\a.ivf)"}, "duration overflow");
    rejects({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--display", L"128"}, "output index upper bound");
    rejects({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--audio", L"on"}, "no audio option");
    rejects({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--quiet", L"yes"}, "no silent option");
    rejects({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--seconds", L"31"}, "duplicate duration");
    rejects({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--output", LR"(C:\b.ivf)"}, "duplicate output");
    rejects({L"--output", LR"(C:\a.ivf)", L"--seconds", L"30", L"--display", L"0", L"--display", L"1"}, "duplicate display zero");
    rejects({L"--record-seconds", L"30", LR"(C:\a.ivf)"}, "no upstream headless mode");
    struct BadPath { std::wstring_view path; const char* label; };
    for (const BadPath& bad : {
             BadPath{L"", "empty path"}, BadPath{L"a.ivf", "relative path"},
             BadPath{LR"(C:a.ivf)", "drive-relative path"}, BadPath{LR"(\a.ivf)", "root-relative path"},
             BadPath{LR"(\\host\share\a.ivf)", "UNC path"}, BadPath{LR"(\\?\C:\a.ivf)", "namespace path"},
             BadPath{LR"(C:\dir\..\a.ivf)", "parent traversal"}, BadPath{LR"(C:\dir.\a.ivf)", "dotted directory"},
             BadPath{LR"(C:\dir \a.ivf)", "trailing space"}, BadPath{LR"(C:\dir\\a.ivf)", "empty component"},
             BadPath{LR"(C:\a:stream.ivf)", "alternate stream"}, BadPath{LR"(C:\NUL.ivf)", "device with extension"},
             BadPath{LR"(C:\lpt².tmp.ivf)", "superscript device"}, BadPath{LR"(C:\a?.ivf)", "wildcard"},
             BadPath{LR"(C:\a.mp4)", "not IVF"}, BadPath{LR"(C:\dir\.ivf)", "missing basename"},
         }) {
        rejects({L"--output", bad.path, L"--seconds", L"30"}, bad.label);
    }

    constexpr std::array<std::uint8_t, 32> expected_header{
        'D', 'K', 'I', 'F', 0, 0, 32, 0, 'A', 'V', '0', '1', 128, 7, 56, 4,
        30, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    constexpr std::array<std::uint8_t, 12> expected_frame{
        0x78, 0x56, 0x34, 0x12, 0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01};
    check(rec::ivf_header(1920, 1080) == expected_header, "AV01 IVF header, dimensions and time base");
    check(rec::ivf_frame_header(0x12345678, 0x0123456789ABCDEFu) == expected_frame, "frame size and 64-bit timestamp");
    check(rec::kIvfCountOffset == 24 && rec::little_endian<4>(257) ==
          std::array<std::uint8_t, 4>{1, 1, 0, 0}, "IVF frame count patch");
    std::cout << count - failed << '/' << count << " recorder checks passed\n";
    return failed == 0 ? 0 : 1;
}
