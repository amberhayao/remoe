#include "physical_target.h"

#include "display_enum.h"

#include <cstdlib>
#include <iostream>

namespace {

using remoe::DisplayOutput;
using remoe::physical_target_detail::TargetPath;
using remoe::physical_target_detail::list_from_snapshot;
using remoe::physical_target_detail::resolve_from_snapshot;

constexpr std::wstring_view monitor_a = LR"(\\?\DISPLAY#AAA#privateSerialA#{interface-guid})";
constexpr std::wstring_view monitor_b = LR"(\\?\DISPLAY#BBB#privateSerialB#{interface-guid})";
constexpr std::wstring_view source_a = LR"(\\.\DISPLAY12)";
constexpr std::wstring_view source_b = LR"(\\.\DISPLAY7)";

int passed = 0;
int failed = 0;

void check(bool ok, const char* message) {
    if (ok) {
        ++passed;
    } else {
        ++failed;
        std::cerr << "FAIL: " << message << '\n';
    }
}

TargetPath physical(std::wstring_view path, std::wstring_view source) {
    return {std::wstring(path), std::wstring(source), LR"(\\?\pCi#vEn_1234&DEV_5678#privateAdapter)",
            DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI, true, true};
}

DisplayOutput output(std::wstring_view source, std::uint32_t flat) {
    DisplayOutput result;
    result.adapter_name = "Do not leak this adapter name";
    result.output_index = 1; // Per adapter; deliberately different from flat_index.
    result.flat_index = flat;
    result.device_name = source;
    result.width = 2560;
    result.height = 1440;
    result.attached = true;
    return result;
}

} // namespace

int main() {
    const auto a = physical(monitor_a, source_a);
    const auto b = physical(monitor_b, source_b);
    const auto dxgi_a = output(LR"(\\.\display12)", 7);
    const auto dxgi_b = output(source_b, 3);
    const std::vector paths{b, a};
    const std::vector outputs{dxgi_a, dxgi_b};
    const auto listed = list_from_snapshot(paths, outputs);
    check(listed.size() == 2, "both uniquely mapped physical outputs are offered");
    if (listed.size() == 2) {
        check(listed[0].path == monitor_a && listed[1].path == monitor_b,
              "sort by stable identity, not CCD order or DXGI index");
        check(listed[0].label == L"Physical display 1 (2560 x 1440)" &&
                  listed[1].label == L"Physical display 2 (2560 x 1440)",
              "labels contain only safe ordinals and dimensions");
    }
    check(resolve_from_snapshot(LR"(\\?\display#aaa#PRIVATEseriala#{interface-guid})", paths, outputs) == 7u,
          "case-insensitive monitor and source match returns the flat index, not ordinal or adapter-local index");
    check(!resolve_from_snapshot(L"", paths, outputs), "empty path is never auto-selected");
    check(!resolve_from_snapshot(source_a, paths, outputs), "unstable source name is not a monitor identity");

    const std::vector reordered_paths{physical(monitor_a, source_b), physical(monitor_b, source_a)};
    const std::vector reordered_outputs{output(source_a, 13), output(source_b, 4)};
    const auto reordered = list_from_snapshot(reordered_paths, reordered_outputs);
    check(reordered.size() == 2 && reordered[0].path == monitor_a && reordered[1].path == monitor_b,
          "physical listing order stays stable after source-name and index changes");
    check(resolve_from_snapshot(monitor_a, reordered_paths, reordered_outputs) == 4u &&
              resolve_from_snapshot(monitor_b, reordered_paths, reordered_outputs) == 13u,
          "same monitor paths resolve to their new flat indices after topology reordering");

    const std::vector remaining{physical(monitor_b, source_a)};
    check(!resolve_from_snapshot(monitor_a, remaining, outputs) &&
              resolve_from_snapshot(monitor_b, remaining, outputs) == 7u,
          "unplugged display does not select the other monitor now using its old source and index");
    check(!resolve_from_snapshot(monitor_a, paths, std::span(&dxgi_b, 1)),
          "CCD target with disappeared DXGI output is not usable");

    auto unavailable = a;
    unavailable.available = false;
    check(!resolve_from_snapshot(monitor_a, std::span(&unavailable, 1), outputs),
          "unavailable CCD target is not usable");
    auto inactive = a;
    inactive.active = false;
    check(!resolve_from_snapshot(monitor_a, std::span(&inactive, 1), outputs),
          "inactive CCD target is not usable");
    const std::vector cloned_paths{a, physical(monitor_b, LR"(\\.\display12)")};
    check(list_from_snapshot(cloned_paths, outputs).empty() &&
              !resolve_from_snapshot(monitor_a, cloned_paths, outputs),
          "mirror targets sharing one GDI source are both rejected");
    const std::vector duplicated_path{a, physical(LR"(\\?\display#aaa#PRIVATESERIALA#{interface-guid})", source_b)};
    check(list_from_snapshot(duplicated_path, outputs).empty() &&
              !resolve_from_snapshot(monitor_a, duplicated_path, outputs),
          "duplicated case-insensitive stable identity is rejected instead of deduplicated to the first source");

    auto virtual_target = b;
    virtual_target.technology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL;
    const std::vector mixed_paths{a, virtual_target};
    const auto mixed = list_from_snapshot(mixed_paths, outputs);
    check(mixed.size() == 1 && mixed.front().path == monitor_a &&
              !resolve_from_snapshot(monitor_b, mixed_paths, outputs),
          "an indirect display with a hardware adapter and believable monitor path is not a physical target");
    virtual_target.source_name = a.source_name;
    virtual_target.path.clear();
    virtual_target.available = false;
    const std::vector mixed_clone{a, virtual_target};
    check(list_from_snapshot(mixed_clone, outputs).empty() &&
              !resolve_from_snapshot(monitor_a, mixed_clone, outputs),
          "an unavailable virtual clone with no monitor identity still makes the shared source ambiguous");

    auto spoof = a;
    spoof.adapter_path = LR"(\\?\rOoT#DISPLAY#privateVirtualId)";
    check(list_from_snapshot(std::span(&spoof, 1), outputs).empty() &&
              !resolve_from_snapshot(monitor_a, std::span(&spoof, 1), outputs),
          "ROOT display is rejected despite HDMI technology and a physical-looking monitor path");
    spoof.adapter_path = LR"(\\?\SWD#VirtualDisplay#privateVirtualId)";
    check(!resolve_from_snapshot(monitor_a, std::span(&spoof, 1), outputs),
          "SWD display is rejected despite HDMI technology");
    spoof.adapter_path.clear();
    check(!resolve_from_snapshot(monitor_a, std::span(&spoof, 1), outputs),
          "no undisclosed adapter is assumed physical");

    auto unusable = dxgi_a;
    unusable.software_adapter = true;
    check(!resolve_from_snapshot(monitor_a, paths, std::span(&unusable, 1)),
          "DXGI software adapter is rejected even when CCD claims physical");
    unusable = dxgi_a;
    unusable.attached = false;
    check(!resolve_from_snapshot(monitor_a, paths, std::span(&unusable, 1)),
          "detached DXGI output is rejected");
    unusable = dxgi_a;
    unusable.has_monitor = false;
    check(!resolve_from_snapshot(monitor_a, paths, std::span(&unusable, 1)),
          "DXGI output without a monitor is rejected");
    unusable = dxgi_a;
    unusable.width = 0;
    check(!resolve_from_snapshot(monitor_a, paths, std::span(&unusable, 1)),
          "DXGI output without geometry is rejected");

    const std::vector duplicate_source{dxgi_a, output(source_a, 0), dxgi_b};
    check(!resolve_from_snapshot(monitor_a, paths, duplicate_source) &&
              resolve_from_snapshot(monitor_b, paths, duplicate_source) == 3u,
          "ambiguous DXGI device names are rejected without affecting a unique output");
    const std::vector duplicate_flat{dxgi_a, output(source_b, dxgi_a.flat_index)};
    check(list_from_snapshot(paths, duplicate_flat).empty(), "ambiguous flat indices are rejected");

    std::cout << "physical_target: " << passed << "/" << passed + failed << " checks passed\n";
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
