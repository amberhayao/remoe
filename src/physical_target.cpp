#include "physical_target.h"

#include "display_enum.h"

#include <algorithm>
#include <climits>

namespace remoe {
namespace {

using physical_target_detail::TargetPath;

int compare_name(std::wstring_view lhs, std::wstring_view rhs) noexcept {
    if (lhs.empty() || rhs.empty() || lhs.size() > INT_MAX || rhs.size() > INT_MAX) {
        return lhs.compare(rhs);
    }
    const int order = CompareStringOrdinal(lhs.data(), static_cast<int>(lhs.size()),
                                           rhs.data(), static_cast<int>(rhs.size()), TRUE);
    return order == 0 ? lhs.compare(rhs) : order - CSTR_EQUAL;
}

bool same_name(std::wstring_view lhs, std::wstring_view rhs) noexcept {
    return compare_name(lhs, rhs) == 0;
}

bool has_prefix(std::wstring_view value, std::wstring_view prefix) noexcept {
    return value.size() >= prefix.size() && same_name(value.substr(0, prefix.size()), prefix);
}

// Retain the PR2 positive list; indirect, Miracast and unknown targets never qualify.
bool physical_connector(DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY technology) noexcept {
    switch (technology) {
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HD15:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SVIDEO:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_COMPOSITE_VIDEO:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_COMPONENT_VIDEO:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_D_JPN:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SDI:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EXTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SDTVDONGLE:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL:
        return true;
    default:
        return false;
    }
}

bool hardware_adapter(std::wstring_view path) noexcept {
    // A real-looking monitor device path or HDMI type does not identify the adapter.
    // Accept supported hardware bus interfaces, not ROOT/SWD/unknown adapters.
    // This is a conservative check of the OS reports, not hardware attestation.
    return has_prefix(path, LR"(\\?\PCI#VEN_)") ||
           has_prefix(path, LR"(\\?\USB#VID_)") ||
           has_prefix(path, LR"(\\?\ACPI#)");
}

const DisplayOutput* match_output(const TargetPath& target, std::span<const TargetPath> paths,
                                  std::span<const DisplayOutput> outputs) {
    if (!target.active || !target.available || target.path.empty() || target.source_name.empty() ||
        !physical_connector(target.technology) || !hardware_adapter(target.adapter_path)) {
        return nullptr;
    }

    // Reject clones or duplicate monitor identities before filtering out unusable
    // paths: an active virtual or unavailable sibling can still share this source.
    if (std::ranges::count_if(paths, [&](const TargetPath& other) {
            return other.active && (same_name(other.path, target.path) ||
                                    same_name(other.source_name, target.source_name));
        }) != 1) {
        return nullptr;
    }

    const DisplayOutput* matched = nullptr;
    for (const auto& output : outputs) {
        if (!same_name(output.device_name, target.source_name)) continue;
        if (matched) return nullptr;
        matched = &output;
    }
    if (!matched || !matched->attached || !matched->has_monitor || matched->software_adapter ||
        matched->width == 0 || matched->height == 0) {
        return nullptr;
    }
    if (std::ranges::count(outputs, matched->flat_index, &DisplayOutput::flat_index) != 1) return nullptr;
    return matched;
}

// CCD and DXGI are separate observations. Reject a changed topology rather than
// joining via a transient DISPLAYn that may already name another monitor.
bool same_path(const TargetPath& lhs, const TargetPath& rhs) noexcept {
    return same_name(lhs.path, rhs.path) && same_name(lhs.source_name, rhs.source_name) &&
           same_name(lhs.adapter_path, rhs.adapter_path) && lhs.technology == rhs.technology &&
           lhs.active == rhs.active && lhs.available == rhs.available;
}

template <std::size_t N>
std::wstring bounded_name(const wchar_t (&value)[N]) {
    const auto* end = std::find(value, value + N, L'\0');
    return end == value + N ? std::wstring{} : std::wstring(value, end);
}

std::optional<std::vector<TargetPath>> query_paths() {
    for (int attempt = 0; attempt < 4; ++attempt) {
        UINT32 path_count = 0, mode_count = 0;
        LONG result = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
        if (result == ERROR_INSUFFICIENT_BUFFER) continue;
        if (result != ERROR_SUCCESS) return std::nullopt;
        if (path_count == 0) return std::vector<TargetPath>{};

        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                    &mode_count, modes.data(), nullptr);
        if (result == ERROR_INSUFFICIENT_BUFFER) continue;
        if (result != ERROR_SUCCESS) return std::nullopt;
        paths.resize(path_count);

        std::vector<TargetPath> targets;
        targets.reserve(paths.size());
        for (const auto& path : paths) {
            if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;

            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                             path.sourceInfo.adapterId, path.sourceInfo.id};
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return std::nullopt;

            DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
            target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                             path.targetInfo.adapterId, path.targetInfo.id};
            if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) return std::nullopt;

            TargetPath row{bounded_name(target.monitorDevicePath), bounded_name(source.viewGdiDeviceName),
                           {}, path.targetInfo.outputTechnology, true, path.targetInfo.targetAvailable != FALSE};
            if (row.source_name.empty()) return std::nullopt;
            if (row.available && !row.path.empty() && physical_connector(row.technology)) {
                DISPLAYCONFIG_ADAPTER_NAME adapter{};
                adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter),
                                  path.targetInfo.adapterId, 0};
                if (DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS) {
                    row.adapter_path = bounded_name(adapter.adapterDevicePath);
                }
            }
            targets.push_back(std::move(row));
        }
        return targets;
    }
    return std::nullopt;
}

struct Topology {
    std::vector<TargetPath> paths;
    std::vector<DisplayOutput> outputs;
};

std::optional<Topology> snapshot() {
    auto before = query_paths();
    if (!before || before->empty()) return std::nullopt;
    auto outputs = enumerate_display_outputs();
    if (outputs.empty()) return std::nullopt;
    const auto after = query_paths();
    if (!after || !std::is_permutation(before->begin(), before->end(), after->begin(), after->end(), same_path)) {
        return std::nullopt;
    }
    return Topology{std::move(*before), std::move(outputs)};
}

} // namespace

std::vector<PhysicalTarget> physical_target_detail::list_from_snapshot(
    std::span<const TargetPath> paths, std::span<const DisplayOutput> outputs) {
    struct Match {
        const TargetPath* target;
        const DisplayOutput* output;
    };
    std::vector<Match> matches;
    for (const auto& target : paths) {
        if (const auto* output = match_output(target, paths, outputs)) matches.push_back({&target, output});
    }
    std::ranges::sort(matches, [](const Match& lhs, const Match& rhs) {
        return compare_name(lhs.target->path, rhs.target->path) < 0;
    });

    std::vector<PhysicalTarget> result;
    result.reserve(matches.size());
    for (const auto& [target, output] : matches) {
        // Do not surface EDID friendly strings: a driver can put identifying data there.
        auto label = L"Physical display " + std::to_wstring(result.size() + 1) + L" (" +
                     std::to_wstring(output->width) + L" x " + std::to_wstring(output->height) + L")";
        result.push_back({target->path, std::move(label)});
    }
    return result;
}

std::optional<std::uint32_t> physical_target_detail::resolve_from_snapshot(
    std::wstring_view path, std::span<const TargetPath> paths, std::span<const DisplayOutput> outputs) {
    if (path.empty()) return std::nullopt;
    for (const auto& target : paths) {
        if (!target.active || !same_name(target.path, path)) continue;
        if (const auto* output = match_output(target, paths, outputs)) return output->flat_index;
        return std::nullopt;
    }
    return std::nullopt;
}

std::vector<PhysicalTarget> list_physical_targets() {
    const auto topology = snapshot();
    return topology ? physical_target_detail::list_from_snapshot(topology->paths, topology->outputs)
                    : std::vector<PhysicalTarget>{};
}

bool capture_matches_physical_target(std::wstring_view path, std::wstring_view source) {
    const auto topology = snapshot();
    if (!topology || path.empty() || source.empty()) return false;
    for (const auto& target : topology->paths) {
        if (!same_name(target.path, path)) continue;
        if (const auto* output = match_output(target, topology->paths, topology->outputs))
            return same_name(output->device_name, source);
    }
    return false;
}

std::optional<std::uint32_t> resolve_physical_target(std::wstring_view path) {
    if (path.empty()) return std::nullopt;
    const auto topology = snapshot();
    return topology ? physical_target_detail::resolve_from_snapshot(path, topology->paths, topology->outputs)
                    : std::nullopt;
}

} // namespace remoe
