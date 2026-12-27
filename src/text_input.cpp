#include "text_input.h"

#include "protocol.h"

#include <cstring>
#include <string>

namespace remoe {

namespace {

bool append_text_events(std::span<const std::uint8_t> payload, std::vector<INPUT>& inputs,
                        bool& cursor_boundary) {
    if (payload.empty()) return true;
    const auto* utf8 = reinterpret_cast<const char*>(payload.data());
    const int size = static_cast<int>(payload.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, size, nullptr, 0);
    if (length <= 0) return false;
    std::wstring text(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, size, text.data(), length) != length ||
        text.find(L'\0') != std::wstring::npos) return false;

    inputs.reserve(inputs.size() + text.size() * 2);
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t character = text[i];
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.dwExtraInfo = static_cast<ULONG_PTR>(protocol::kInjectedInputMarker);
        if (character == L'\r' || character == L'\n' || character == L'\t') {
            cursor_boundary = true;
            input.ki.wScan = character == L'\t' ? 0x0f : 0x1c;
            input.ki.dwFlags = KEYEVENTF_SCANCODE;
            if (character == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        } else {
            // UTF-16 surrogate pairs are passed as two ordered Unicode key pairs.
            input.ki.wScan = static_cast<WORD>(character);
            input.ki.dwFlags = KEYEVENTF_UNICODE;
        }
        inputs.push_back(input);
        input.ki.dwFlags |= KEYEVENTF_KEYUP;
        inputs.push_back(input);
    }
    return true;
}

// Keep the RTXT prefix (backspaces, byte count, sequence) and add a base.
// This extension still runs inside a v11 control session.
struct TextEditHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t header_size;
    std::uint32_t backspaces;
    std::uint32_t payload_size;
    std::uint32_t sequence;
    std::uint32_t base;
};
static_assert(sizeof(TextEditHeader) == 24);

bool newer(std::uint32_t sequence, std::uint32_t previous) {
    const auto delta = sequence - previous;
    return delta != 0 && delta < 0x80000000u;
}

} // namespace

std::optional<std::vector<INPUT>> text_input_events(std::span<const std::uint8_t> message) {
    if (message.size() < sizeof(protocol::TextInputHeader)) return std::nullopt;
    protocol::TextInputHeader header;
    std::memcpy(&header, message.data(), sizeof(header));
    if (header.magic != protocol::kTextInputMagic || header.version != protocol::kVersion ||
        header.header_size != sizeof(header) || header.payload_size > protocol::kMaxTextInputSize ||
        message.size() != sizeof(header) + header.payload_size) return std::nullopt;
    std::vector<INPUT> inputs;
    bool boundary = false;
    if (!append_text_events(message.subspan(sizeof(header)), inputs, boundary)) return std::nullopt;
    return inputs;
}

std::optional<TextEdit> text_edit_events(std::span<const std::uint8_t> message) {
    TextEditHeader header{};
    if (message.size() < sizeof(header)) return std::nullopt;
    std::memcpy(&header, message.data(), sizeof(header));
    if (header.magic != kTextEditMagic || header.version != protocol::kVersion ||
        header.header_size != sizeof(header) || header.payload_size != message.size() - sizeof(header) ||
        header.payload_size > 16 * 1024 || header.backspaces > 4096 || header.sequence == 0 ||
        (header.backspaces == 0 && header.payload_size == 0) ||
        (header.backspaces != 0 && header.base == 0) ||
        (header.base != 0 && !newer(header.sequence, header.base))) return std::nullopt;

    TextEdit edit{header.sequence, header.base, header.backspaces != 0, false, {}};
    INPUT backspace{};
    backspace.type = INPUT_KEYBOARD;
    backspace.ki.wScan = 0x0e;
    backspace.ki.dwFlags = KEYEVENTF_SCANCODE;
    backspace.ki.dwExtraInfo = static_cast<ULONG_PTR>(protocol::kInjectedInputMarker);
    edit.inputs.resize(static_cast<std::size_t>(header.backspaces) * 2, backspace);
    for (std::size_t i = 1; i < edit.inputs.size(); i += 2) edit.inputs[i].ki.dwFlags |= KEYEVENTF_KEYUP;
    if (!append_text_events(message.subspan(sizeof(header)), edit.inputs, edit.cursor_boundary)) {
        return std::nullopt;
    }
    return edit;
}

bool TextEditChain::begin(const TextEdit& edit) {
    if (seen_ != 0 && !newer(edit.sequence, seen_)) return false;
    seen_ = edit.sequence;
    if (edit.base == 0 || edit.base == applied_) return true;
    invalidate();
    return false;
}

void TextEditChain::finish(const TextEdit& edit, bool applied) {
    applied_ = applied && !edit.cursor_boundary ? edit.sequence : 0;
}

} // namespace remoe
