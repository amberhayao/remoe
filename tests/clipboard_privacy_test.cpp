#include "clipboard_privacy.h"

#include <initializer_list>
#include <iostream>

int main() {
    using remoe::clipboard_detail::allows_text_sync;
    using remoe::clipboard_detail::PrivacyFormats;
    constexpr unsigned int monitor = 0xC000;
    constexpr unsigned int viewer = 0xC001;
    constexpr unsigned int history = 0xC002;
    constexpr unsigned int cloud = 0xC003;
    constexpr unsigned int text = 13;
    constexpr PrivacyFormats registered{monitor, viewer, history, cloud};

    struct Case {
        const char* name;
        std::initializer_list<std::optional<unsigned int>> offered;
        std::optional<std::uint32_t> history_dword;
        std::optional<std::uint32_t> cloud_dword;
        bool allowed;
        int dword_reads;
    };
    const Case cases[] = {
        {"unmarked text", {text}, {}, {}, true, 0},
        {"unrelated format", {0xC004, text}, {}, {}, true, 0},
        {"history opt-in", {history, text}, 1, {}, true, 1},
        {"cloud opt-in", {text, cloud}, {}, 1, true, 1},
        {"both opt in", {cloud, text, history}, 1, 1, true, 2},
        {"history opt-out", {text, history}, 0, {}, false, 1},
        {"cloud opt-out", {cloud, text}, {}, 0, false, 1},
        {"cloud opt-in cannot override history opt-out", {cloud, history}, 0, 1, false, 1},
        {"history opt-in cannot override cloud opt-out", {history, cloud}, 1, 0, false, 2},
        {"monitor exclusion overrides opt-ins", {history, cloud, monitor}, 1, 1, false, 0},
        {"legacy viewer exclusion needs no data", {cloud, viewer}, {}, 1, false, 0},
        {"unreadable history marker", {text, history}, {}, {}, false, 1},
        {"unreadable cloud marker", {text, cloud}, {}, {}, false, 1},
        {"invalid history DWORD", {history, text}, 2, {}, false, 1},
        {"invalid cloud DWORD", {cloud, text}, {}, 0xFFFFFFFFu, false, 1},
        {"enumeration fails before seeing formats", {std::nullopt}, {}, {}, false, 0},
        {"enumeration fails after seeing formats", {text, history, std::nullopt}, 1, {}, false, 0},
    };

    for (const auto& test : cases) {
        auto item = test.offered.begin();
        unsigned int expected_previous = 0;
        bool valid_enumeration = true;
        int reads = 0;
        const bool actual = allows_text_sync(registered,
            [&](unsigned int previous) -> std::optional<unsigned int> {
                if (previous != expected_previous) valid_enumeration = false;
                if (item == test.offered.end()) return 0;
                const auto next = *item++;
                expected_previous = next.value_or(0);
                return next;
            },
            [&](unsigned int format) -> std::optional<std::uint32_t> {
                ++reads;
                if (format == history) return test.history_dword;
                if (format == cloud) return test.cloud_dword;
                return std::nullopt;
            });
        if (actual != test.allowed || reads != test.dword_reads || !valid_enumeration) {
            std::cerr << "clipboard privacy check failed: " << test.name << '\n';
            return 1;
        }
    }

    const PrivacyFormats failed_registrations[] = {
        {0, viewer, history, cloud}, {monitor, 0, history, cloud},
        {monitor, viewer, 0, cloud}, {monitor, viewer, history, 0},
    };
    for (const auto formats : failed_registrations) {
        bool queried = false;
        if (allows_text_sync(formats,
                [&](unsigned int) -> std::optional<unsigned int> { queried = true; return 0; },
                [](unsigned int) -> std::optional<std::uint32_t> { return 1; }) || queried) {
            std::cerr << "clipboard privacy check failed: format registration failure\n";
            return 1;
        }
    }

    std::cout << "21 clipboard privacy checks passed\n";
    return 0;
}
