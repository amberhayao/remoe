/**
 * Codec negotiation is pure logic: an intersection followed by a preference order. Both ends of the
 * connection have to agree on it, so it is pinned down here rather than left to whatever the host
 * and the client each happen to do — a disagreement shows up as "the client offers H265, the host
 * sends AV1" and is very hard to see in a log.
 *
 * No GPU, driver or socket is involved, which is the reason this could be tested at all before the
 * H.265 path had ever run on real hardware.
 */

#include "protocol.h"
#include "video_encoder.h"

#include <iostream>
#include <string>

namespace {

int failures = 0;

void expect(bool condition, const std::string& what) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

int run() {
    using namespace remoe::protocol;
    const std::uint32_t av1 = kCodecBitAv1;
    const std::uint32_t h265 = kCodecBitH265;
    const std::uint32_t h264 = kCodecBitH264;
    const std::uint32_t all = kAllCodecBits;

    // ── Preference order ────────────────────────────────────────────────────────
    expect(choose_shared_codec(all, all) == kCodecAv1, "AV1 wins when all three are common");
    expect(choose_shared_codec(h264 | h265, h265 | h264) == kCodecH265, "H265 beats H264");
    expect(choose_shared_codec(h264, h264) == kCodecH264, "H264 when it is all there is");

    // ── Intersection ────────────────────────────────────────────────────────────
    expect(choose_shared_codec(h264, all) == kCodecH264,
           "a client that only decodes H264 gets H264, not the host's best");
    expect(choose_shared_codec(av1, h265 | h264) == 0, "no common codec at all");
    expect(choose_shared_codec(0, all) == 0, "a client that offers nothing shares nothing");
    expect(choose_shared_codec(all, 0) == 0, "a host that can encode nothing shares nothing");

    // ── Bits that are not codecs must not confuse the choice ────────────────────
    expect(choose_shared_codec(all | 0xF0u, av1) == kCodecAv1, "unknown client bits are ignored");
    expect(choose_shared_codec(av1, all | 0xF0u) == kCodecAv1, "unknown host bits are ignored");

    // ── A single-bit mask is an explicit choice ("I insist on this one") ────────
    expect(choose_shared_codec(h265, all) == kCodecH265, "one bit means exactly that codec");
    expect(choose_shared_codec(h264, av1 | h265) == 0,
           "insisting on a codec the host cannot encode yields nothing, rather than something else");

    // ── Mapping between the encoder enum and the wire ───────────────────────────
    expect(codec_wire_value(remoe::VideoCodec::Av1) == kCodecAv1, "AV1 maps to its wire constant");
    expect(codec_wire_value(remoe::VideoCodec::H265) == kCodecH265, "H265 maps to its wire constant");
    expect(codec_wire_value(remoe::VideoCodec::H264) == kCodecH264, "H264 maps to its wire constant");
    expect(remoe::video_codec_from_wire(kCodecAv1) == remoe::VideoCodec::Av1, "AV1 round-trips");
    expect(remoe::video_codec_from_wire(kCodecH265) == remoe::VideoCodec::H265, "H265 round-trips");
    expect(remoe::video_codec_from_wire(kCodecH264) == remoe::VideoCodec::H264, "H264 round-trips");
    expect(!remoe::video_codec_from_wire(0xDEADBEEFu).has_value(),
           "an unknown wire constant has no mapping instead of defaulting to something");

    // ── Bits, names and summaries (the strings that end up in the log) ─────────
    expect(codec_bit(kCodecAv1) == kCodecBitAv1 && codec_bit(kCodecH265) == kCodecBitH265 &&
               codec_bit(kCodecH264) == kCodecBitH264,
           "each codec has its own bit");
    expect(codec_bit(0xDEADBEEFu) == 0, "an unknown codec has no bit");
    expect(codec_wire_name(kCodecAv1) == "AV1" && codec_wire_name(kCodecH265) == "H265" &&
               codec_wire_name(kCodecH264) == "H264",
           "wire names are human readable");
    expect(codec_mask_summary(all) == "AV1|H265|H264", "a full mask summarises in preference order");
    expect(codec_mask_summary(kCodecBitH264 | kCodecBitAv1) == "AV1|H264",
           "summaries are ordered by preference, not by bit position");
    expect(codec_mask_summary(0) == "(none)", "an empty mask says so");
    expect(codec_is_known(kCodecAv1) && codec_is_known(kCodecH265) && codec_is_known(kCodecH264),
           "all three codecs are recognised");
    expect(!codec_is_known(0), "zero is not a codec");

    if (failures == 0) {
        std::cout << "codec negotiation tests passed\n";
    }
    return failures == 0 ? 0 : 1;
}

} // namespace

int main() {
    return run();
}
