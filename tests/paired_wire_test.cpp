#include "paired_wire.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
namespace wire = remoe::paired_wire;
namespace proto = remoe::protocol;
using wire::Result;
using Bytes = std::vector<std::uint8_t>;

void expect(bool pass, const char* message) {
    if (!pass) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
    }
}

Bytes frame(std::uint32_t magic, std::uint16_t version, std::size_t size = 16) {
    Bytes bytes(size, 0xa5);
    put_u32(bytes, 0, magic);
    wire::write_version(bytes, version);
    if (magic == wire::kFileMagic && size >= wire::kFileHeaderSize) {
        bytes[6] = wire::kFileHeaderSize; bytes[7] = 0;
        for (unsigned i = 0; i < 4; ++i) bytes[32 + i] = 0;
    }
    return bytes;
}

Bytes config(std::uint16_t version, std::uint32_t flags) {
    auto bytes = frame(proto::kClientConfigMagic, version, sizeof(proto::ClientConfig));
    bytes[6] = sizeof(proto::ClientConfig);
    bytes[7] = 0;
    put_u32(bytes, offsetof(proto::ClientConfig, flags), flags);
    return bytes;
}

void test_sdp() {
    const std::string plain = "v=0\r\ns=-\r\nm=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n";
    auto answer = plain;
    wire::advertise_answer(answer, true, true);
    expect(answer.find("a=x-remoe-webcodecs:1\r\n") != std::string::npos, "missing independent codec marker");
    expect(answer == "v=0\r\ns=-\r\na=x-remoe-paired:12\r\na=x-remoe-adaptation:1\r\na=x-remoe-webcodecs:1\r\na=x-remoe-file:FCLP\r\n"
                     "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n",
           "SDP must advertise exactly once above first media line");
    auto duplicate = answer;
    duplicate.insert(0, "a=x-remoe-webcodecs:0\r\n");
    duplicate.insert(0, "a=x-remoe-paired:11\r\na=x-remoe-adaptation:0\r\na=x-remoe-file:FCLP\r\n");
    wire::advertise_answer(duplicate, true, true);
    expect(duplicate == answer, "SDP must replace duplicate session attributes");
    wire::advertise_answer(duplicate, false, true);
    expect(duplicate.find("a=x-remoe-file:FCLP") == std::string::npos,
           "disabled file capability must not be announced");
    std::string lf = "v=0\nm=video 9 RTP/AVP 96\na=x-kept:1\n";
    wire::advertise_answer(lf, false, true);
    expect(lf == "v=0\na=x-remoe-paired:12\na=x-remoe-adaptation:1\na=x-remoe-webcodecs:1\nm=video 9 RTP/AVP 96\na=x-kept:1\n",
           "LF SDP and unrelated media attributes must be preserved");
}

void test_v11_and_fallback() {
    const auto real_v12 = config(12, wire::kPairedClientFlags);
    wire::HostControl generic(false);
    expect(generic.receive(real_v12) == Result::Pass && generic.send(real_v12) == Result::Pass &&
           generic.negotiated().version == 0, "generic transport must not parse byte traffic");
    wire::HostControl legacy(true, true);
    expect(legacy.receive(config(11, 0x40)) == Result::RejectConfig &&
           legacy.negotiated().version == 0, "v11 flags must remain restricted to bits 0..5");
    expect(legacy.receive(config(11, 0x3f)) == Result::Pass &&
           legacy.negotiated().version == 11 && legacy.negotiated().client_flags == 0x3f,
           "old client must still lock v11");
    expect(legacy.receive(real_v12) == Result::RejectConfig && legacy.negotiated().version == 11,
           "a v12 Config cannot upgrade an established v11 session");
    const auto input11 = frame(proto::kInputMagic, 11);
    expect(legacy.receive(input11) == Result::Pass && legacy.send(input11) == Result::Pass,
           "v11 headers must pass unchanged");
    expect(legacy.receive(frame(proto::kInputMagic, 12)) == Result::Reject,
           "v12 input must not cross a v11 lock");
    expect(legacy.receive(frame(wire::kFileMagic, 11)) == Result::Reject &&
           legacy.send(frame(wire::kFileMagic, 1, wire::kFileHeaderSize)) == Result::Reject &&
           legacy.receive(frame(wire::kTextMagic, 11)) == Result::Reject,
           "a legacy session cannot use FCLP or TEXT");
}

void test_v12() {
    wire::HostControl host(true, true);
    for (auto mask : {0x804u, 0x820u, 0x1024u}) {
        wire::HostControl invalid(true, false, true);
        expect(invalid.receive(config(12, mask)) == Result::RejectConfig, "channel needs both flags");
    }
    wire::HostControl disabled(true);
    expect(disabled.receive(config(12, 0x824)) == Result::RejectConfig, "disabled video channel must reject opt-in");
    wire::HostControl channel(true, false, true);
    expect(channel.receive(config(11, 0x824)) == Result::RejectConfig &&
           channel.receive(config(12, 0x8ef)) == Result::Rewrite, "v12 data-channel offer only");
    const auto avc = proto::kCodecH264;
    const auto both = proto::kCodecBitH264 | proto::kCodecBitH265;
    expect(wire::stream_codec(channel.negotiated(), both, both, avc) == proto::kCodecH265 &&
           wire::stream_codec(channel.negotiated(), both, proto::kCodecBitH264, avc) == avc &&
           wire::stream_codec({12, 0xef}, both, both, avc) == avc &&
           wire::stream_codec({11, 0x2f}, both, both, avc) == avc,
           "only explicit v12 opt-in can depart from the RTP codec");
    for (auto mask : {0u, 8u, 10u, proto::kCodecBitAv1}) {
        expect(!wire::stream_codec(channel.negotiated(), mask, both, avc),
               "empty, unknown or incompatible channel mask must fail closed");
    }
    auto short_config = config(12, 0);
    short_config.pop_back();
    auto wrong_header = config(12, 0);
    wrong_header[6] = 0;
    expect(host.receive(short_config) == Result::RejectConfig &&
           host.receive(wrong_header) == Result::RejectConfig &&
           host.receive(config(13, 0)) == Result::RejectConfig &&
           host.receive(config(12, 0x800)) == Result::RejectConfig &&
           host.receive(config(12, 0x400)) == Result::RejectConfig &&
           host.receive(config(11, 0x200)) == Result::RejectConfig &&
           host.negotiated().version == 0, "invalid Config must not lock version or flags");
    expect(host.receive(frame(proto::kInputMagic, 12)) == Result::Reject &&
           host.send(frame(proto::kStreamMagic, 11)) == Result::Reject,
           "versioned control before Config must fail on both directions");
    for (auto mask : {0x17bu, 0x37bu, 0x57bu, 0x77bu, 0x7ffu}) {
        wire::HostControl session(true, true);
        expect(session.receive(config(12, mask)) == Result::Rewrite &&
               session.negotiated().client_flags == mask, "network choices must be independent");
    }
    auto packet = config(12, 0x1ff);
    expect(packet[4] == 0x0c && packet[5] == 0x00, "Config must be true LE v12 on the wire");
    expect(host.receive(packet) == Result::Rewrite && host.negotiated().version == 12 &&
           host.negotiated().client_flags == 0x1ff, "v12 Config must publish all supported flags");
    wire::write_version(packet, wire::kLegacyVersion);
    expect(packet == config(11, 0x1ff), "normalizing Config may change only its version bytes");
    expect(host.receive(config(12, 0)) == Result::RejectConfig &&
           host.receive(config(11, 0x3f)) == Result::RejectConfig &&
           host.negotiated().client_flags == 0x1ff, "duplicate Config cannot replace flags");
    for (auto version : {wire::kLegacyVersion, wire::kPairedVersion}) {
        wire::HostControl control(true, true);
        expect(control.receive(config(version, 0)) == (version == wire::kLegacyVersion ? Result::Pass : Result::Rewrite),
               "negotiate a fresh session before testing retired requests");
        auto old_request = frame(proto::kInputMagic, version, sizeof(proto::InputEvent));
        constexpr auto offset = offsetof(proto::InputEvent, type);
        old_request[offset] = static_cast<std::uint8_t>(proto::InputType::RequestRemoteUnlock);
        old_request[offset + 1] = 0;
        expect(control.receive(old_request) == Result::Reject, "retired RDP request must be dropped");
        expect(control.receive(frame(proto::kUnlockCredentialMagic, version,
                                     sizeof(proto::UnlockCredentialHeader))) == Result::Reject,
               "never accept credential uploads");
        old_request[offset] = static_cast<std::uint8_t>(proto::InputType::Keyboard);
        expect(control.receive(old_request) == (version == 11 ? Result::Pass : Result::Rewrite),
               "ordinary keyboard control stays available");
    }
    constexpr std::array magic{proto::kStreamMagic, proto::kInputMagic, proto::kClipboardMagic,
        proto::kStreamReadyMagic, proto::kStreamStatusMagic, proto::kClockSyncMagic,
        proto::kCursorStateMagic, proto::kTextInputMagic, proto::kDisplayModesMagic,
        proto::kSelectDisplayMagic, proto::kDisplayTargetsMagic, proto::kCodecSupportMagic,
        proto::kClipboardHistoryMagic, proto::kRemoteUnlockStateMagic};
    for (const auto value : magic) {
        auto old_frame = frame(value, 11);
        const auto new_frame = frame(value, 12);
        expect(host.receive(new_frame) == Result::Rewrite && host.send(old_frame) == Result::Rewrite,
               "known v11 codec must normalize v12 inbound and v11 outbound");
        expect(host.receive(old_frame) == Result::Reject && host.send(new_frame) == Result::Reject &&
               host.receive(frame(value, 0x0c00)) == Result::Reject &&
               host.receive(frame(value, 13)) == Result::Reject, "wrong/mixed versions must be rejected");
        wire::write_version(old_frame, wire::kPairedVersion);
        expect(old_frame == new_frame, "writing wire version must not alter other bytes");
    }
    expect(host.receive(Bytes{'I', 'N', 'P', 'T', 12}) == Result::Reject,
           "known truncated header must not reach the inner codec");
    for (const auto& opaque : {frame(proto::kWebRtcSignalMagic, 11), frame(proto::kVideoChunkMagic, 11),
                               frame(0x04030201, 11), Bytes{1, 2, 3}}) {
        expect(host.receive(opaque) == Result::Pass && host.send(opaque) == Result::Pass,
               "unversioned, signaling, and video bytes must not be rewritten");
    }
    const auto text = frame(wire::kTextMagic, 12);
    const auto file = frame(wire::kFileMagic, 1, wire::kFileHeaderSize);
    expect(host.receive(text) == Result::Rewrite && host.send(text) == Result::Reject,
           "TEXT is a negotiated client commit normalized only inbound");
    expect(host.receive(file) == Result::Pass && host.send(file) == Result::Pass,
           "enabled FCLP must stay independent v1 in both directions");
    expect(host.receive(frame(wire::kFileMagic, 11)) == Result::Reject &&
           host.send(frame(wire::kFileMagic, 11)) == Result::Reject &&
           host.receive(frame(wire::kFileMagic, 12, 15)) == Result::Reject,
           "FCLP needs its own complete v12 base header");
    auto malformed = file;
    malformed[32] = 1;
    expect(host.receive(malformed) == Result::Reject && host.send(malformed) == Result::Reject,
           "do not dispatch a wrong FCLP payload length");
    expect(host.receive(frame(0x4c494652, 12)) == Result::Reject, "reject former approval packets");
    wire::HostControl no_file(true, false);
    expect(no_file.receive(config(12, wire::kClientFile)) == Result::Rewrite &&
           no_file.receive(file) == Result::Reject && no_file.send(file) == Result::Reject &&
           no_file.receive(text) == Result::Reject, "client flags cannot override absent permissions");
    wire::HostControl no_file_bit(true, true);
    expect(no_file_bit.receive(config(12, 0)) == Result::Rewrite &&
           no_file_bit.receive(file) == Result::Reject && no_file_bit.send(file) == Result::Reject,
           "local FCLP permission cannot override absent client bit7");
}

} // namespace

int main() {
    test_sdp();
    test_v11_and_fallback();
    test_v12();
    std::cout << "paired_wire: all cases passed\n";
}
