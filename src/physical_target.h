#pragma once

#include <Windows.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {

struct PhysicalTarget {
    std::wstring path;  // Local monitor identity: keep in memory, never display or log it.
    std::wstring label; // Safe for UI.
};

[[nodiscard]] std::vector<PhysicalTarget> list_physical_targets();

// Current display_enum flat index; never cache it across a capture reset.
// Failure (including an empty selection) is not a request to pick another output.
[[nodiscard]] std::optional<std::uint32_t> resolve_physical_target(std::wstring_view path);
[[nodiscard]] bool capture_matches_physical_target(std::wstring_view path, std::wstring_view source);

namespace physical_target_detail {

// Data-only CCD/DXGI join, also exercised without enumerating any live display.
// Include all active paths, even unselectable ones: they can share a clone source.
struct TargetPath {
    std::wstring path;
    std::wstring source_name;
    std::wstring adapter_path;
    DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY technology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_OTHER;
    bool active = false;
    bool available = false;
};

} // namespace physical_target_detail

struct DisplayOutput;

namespace physical_target_detail {

[[nodiscard]] std::vector<PhysicalTarget> list_from_snapshot(
    std::span<const TargetPath> paths, std::span<const DisplayOutput> outputs);
[[nodiscard]] std::optional<std::uint32_t> resolve_from_snapshot(
    std::wstring_view path, std::span<const TargetPath> paths, std::span<const DisplayOutput> outputs);

} // namespace physical_target_detail
} // namespace remoe
