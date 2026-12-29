#include "confirmed_file_clipboard_model.h"

#include <iostream>

namespace {
using namespace remoe;
using namespace remoe::confirmed_file;

bool ok = true;
void check(bool condition, const char* message) {
    if (!condition) { std::cerr << message << std::endl; ok = false; }
}

auto packet(std::uint32_t kind, std::uint32_t id, std::uint64_t size, std::uint64_t offset,
    std::string_view data = {}) {
    return make_file_clipboard_message({.kind = kind, .id = id, .size = size, .offset = offset},
        {reinterpret_cast<const std::uint8_t*>(data.data()), data.size()});
}

void ingest(Inbox& box, const std::vector<std::uint8_t>& bytes, Clock::time_point now) {
    if (const auto frame = decode(bytes)) box.ingest(*frame, 42, now);
}

} // namespace

int main() {
    const Clock::time_point now{};
    Inbox box;
    auto begin = packet(1, 1, 3, 0, "file.txt");
    check(decode(begin).has_value(), "valid FCLP Begin");
    check(!decode(std::span(begin).first(5)), "truncated FCLP header must fail");
    check(!decode(std::span(begin).first(begin.size() - 1)), "truncated payload must fail");
    check(!decode(packet(1, 1, kMaxClipboardFileSize + 1, 0, "file.txt")), "oversize file must fail");
    check(!decode(packet(2, 1, 1, 2, "x")), "offset past declared size must fail");
    check(!decode(packet(1, 0, 0, 0, "file.txt")), "zero transfer ID must fail");
    ingest(box, packet(1, 1, 3, 0, "..\\test.txt"), now);
    check(!box.pending(), "unsafe name must not stage");

    ingest(box, begin, now);
    const auto staging = box.revision();
    for (std::uint32_t kind = 8; kind <= 15; ++kind) {
        const auto download = packet(kind, 1, 3, 0);
        check(!decode(download), "native download must not consume an approval slot");
        ingest(box, download, now);
    }
    check(box.pending() && box.revision() == staging, "download disrupted a pending clipboard file");
    check(box.pending() && !box.approve(staging, now), "Begin alone must not yield an approved file");
    ingest(box, packet(1, 2, 3, 0, "other.txt"), now);
    ingest(box, packet(4, 2, 3, 0), now);
    check(box.pending() && box.pending()->header.id == 1, "another transfer cannot replace or cancel this item");
    ingest(box, packet(2, 1, 3, 0, "abc"), now);
    check(!box.approve(staging, now), "all bytes do not substitute for End");
    ingest(box, packet(3, 1, 3, 3), now);
    const auto completed = box.revision();
    check(!box.approve(staging, now), "approval for a previous view is stale");
    auto accepted = box.approve(completed, now);
    check(accepted && accepted->name == "file.txt" && accepted->sequence == 42 &&
          accepted->data == std::vector<std::uint8_t>{'a', 'b', 'c'}, "confirmed bytes and clipboard snapshot must match");
    check(!box.approve(completed, now), "approval is single-use");

    ingest(box, begin, now);
    ingest(box, packet(2, 1, 3, 1, "xy"), now);
    check(!box.pending(), "out-of-order chunk must drop the staged file");
    ingest(box, begin, now);
    ingest(box, packet(3, 1, 3, 3), now);
    check(!box.pending(), "incomplete End must drop the staged file");
    ingest(box, begin, now);
    ingest(box, packet(4, 1, 3, 0), now);
    check(!box.pending(), "matching remote cancel clears the staged file");

    ingest(box, packet(1, 5, 0, 0, "empty.txt"), now);
    ingest(box, packet(3, 5, 0, 0), now);
    check(!box.approve(box.revision(), now + kConfirmationTimeout), "expired approval must fail even before tick");
    check(!box.expire(now + kConfirmationTimeout - std::chrono::milliseconds(1)), "approval is available before its deadline");
    const auto expired = box.expire(now + kConfirmationTimeout);
    check(expired && expired->id == 5 && !box.pending(), "deadline drops the pending item");
    ingest(box, packet(1, 6, 0, 0, "empty.txt"), now);
    ingest(box, packet(3, 6, 0, 0), now);
    const auto before_cancel = box.revision();
    check(box.reject().has_value() && !box.approve(before_cancel, now), "local reject invalidates the approved view");

    using Mode = HostFileClipboardMode;
    check(!confirms_files(Mode::Disabled) && !confirms_files(Mode::Automatic) &&
          confirms_files(Mode::ConfirmEach) && confirms_files(Mode::ConfirmIntoInbox), "interactive modes only");
    ingest(box, begin, now);
    check(receive_prompt(Mode::ConfirmIntoInbox, box.pending(), true) == ReceivePrompt::Receiving,
          "an unfinished offer cannot turn F9 into a clipboard action");
    ingest(box, packet(2, 1, 3, 0, "abc"), now);
    ingest(box, packet(3, 1, 3, 3), now);
    check(receive_prompt(Mode::ConfirmEach, box.pending(), false) == ReceivePrompt::ConfirmCopy,
          "the legacy confirmation still selects copy");
    check(receive_prompt(Mode::ConfirmIntoInbox, box.pending(), false) == ReceivePrompt::ConfirmSave,
          "the first Inbox confirmation selects save, not copy");
    const auto shown = box.revision();
    check(box.approve(shown, now).has_value(), "the Inbox saves only an approved completed file");
    check(receive_prompt(Mode::ConfirmIntoInbox, box.pending(), false) == ReceivePrompt::None,
          "failed save or cleared session does not offer copy");
    check(receive_prompt(Mode::ConfirmIntoInbox, box.pending(), true) == ReceivePrompt::CopySaved &&
          receive_prompt(Mode::ConfirmEach, box.pending(), true) == ReceivePrompt::None,
          "a separate clipboard action is available only for a saved Inbox file");
    check(receive_prompt(Mode::Disabled, nullptr, true) == ReceivePrompt::None &&
          receive_prompt(Mode::Automatic, nullptr, true) == ReceivePrompt::None,
          "other modes never expose the Inbox copy prompt");

    InboxQuota bytes;
    check(!bytes.allows(kMaxClipboardFileSize + 1), "Inbox retains the single-file size limit");
    for (std::uint64_t used = 0; used < kMaxClipboardSessionBytes; used += kMaxClipboardFileSize) {
        check(bytes.allows(kMaxClipboardFileSize), "full-size file up to the session limit");
        bytes.store(kMaxClipboardFileSize);
    }
    check(!bytes.allows(1) && bytes.allows(0), "the inclusive byte budget rejects an additional byte");
    InboxQuota count;
    for (std::uint32_t i = 0; i < kMaxClipboardSessionFiles; ++i) {
        check(count.allows(0), "zero-sized files count toward the session limit");
        count.store(0);
    }
    check(!count.allows(0), "the session file count is capped even for empty files");
    return ok ? 0 : 1;
}
