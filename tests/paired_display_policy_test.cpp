#include "paired_display_policy.h"

namespace {
using remoe::paired::display_modes_flags;
using namespace remoe::protocol;

constexpr auto independent = kDisplayModesCursorCompositing | kDisplayModesClipboardHistory |
                             kDisplayModesSecureDesktop | kDisplayModesRemoteUnlock;
constexpr auto physical = kDisplayModesPhysicalPresent;
constexpr auto request = kDisplayModesVirtualRequest;
constexpr auto adjustable = kDisplayModesAdjustable;

static_assert(display_modes_flags(false, true) == (independent | physical | request));
static_assert(display_modes_flags(true, true) == (independent | physical | request | adjustable));
static_assert(display_modes_flags(false, false) == (independent | request));
static_assert(display_modes_flags(true, false) == (independent | request | adjustable));
} // namespace

int main() {}
