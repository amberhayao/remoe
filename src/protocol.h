#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace remoe::protocol {

constexpr std::uint32_t kStreamMagic = 0x454F4D52; // "RMOE" on the wire (little-endian)
constexpr std::uint32_t kClientConfigMagic = 0x46434D52; // "RMCF"
constexpr std::uint32_t kInputMagic = 0x54504E49; // "INPT"
constexpr std::uint32_t kClipboardMagic = 0x50494C43; // "CLIP"
constexpr std::uint32_t kWebRtcSignalMagic = 0x534D5257; // "WRMS"
constexpr std::uint32_t kStreamReadyMagic = 0x59445253; // "SRDY"
constexpr std::uint32_t kStreamStatusMagic = 0x54534D52; // "RMST"
constexpr std::uint32_t kVideoChunkMagic = 0x4B484356; // "VCHK"
constexpr std::uint32_t kClockSyncMagic = 0x4B4C4343; // "CCLK"
constexpr std::uint32_t kCursorStateMagic = 0x53525543; // "CURS"
constexpr std::uint32_t kTextInputMagic = 0x54585452; // "RTXT"
constexpr std::uint32_t kDisplayModesMagic = 0x444F4D52; // "RMOD"
// Client asks to capture a different screen. The payload is the device instance
// id the host reported in DisplayTargetsHeader - a STRING, not an index, because
// both `\\.\DISPLAYnn` and a DXGI index are unstable names. Same shape as
// TextInputHeader: fixed header followed by an unterminated UTF-8 payload.
constexpr std::uint32_t kSelectDisplayMagic = 0x50534944; // "DISP"
// Host tells the client which screens it may switch to.
constexpr std::uint32_t kDisplayTargetsMagic = 0x4E524353; // "SCRN"
// Host tells the client which video codecs it can encode, so the client can offer a real choice
// instead of guessing — and so "why is H265 not on the list?" is answerable from the message itself.
constexpr std::uint32_t kCodecSupportMagic = 0x50534443; // "CDSP"
// Host sends its own rolling text-clipboard history (newest first) to a client that
// advertised kClientClipboardHistory. Deliberately a separate message from kClipboardMagic:
// the latter is the *current* clipboard and is also sent by clients to hosts, while this one
// is host->client only and carries a list. A new magic (rather than appending to the
// ClipboardHeader) means a client that does not know it can never misread it as current text.
constexpr std::uint32_t kClipboardHistoryMagic = 0x48504C43; // "CLPH"
// ★ Still 11. The two additions below are additive: a new InputType value and a
// message only ever sent to a client that asked for it (kClientDisplayModes).
// Nothing already on the wire changed layout, so an older client keeps working
// untouched and a newer one degrades to "no resolution panel" against an older
// host - which is exactly what the capability bit is for. Bumping kVersion would
// instead reject every client that has not been rebuilt, for no gain.
constexpr std::uint16_t kVersion = 11;
constexpr std::uint32_t kCodecAv1 = 0x31305641;   // "AV01"
constexpr std::uint32_t kCodecH265 = 0x35363248;  // "H265"
constexpr std::uint32_t kCodecH264 = 0x34363248;  // "H264"
constexpr std::size_t kMaxClipboardTextSize = 1024 * 1024;
constexpr std::size_t kMaxTextInputSize = 64 * 1024;
constexpr std::size_t kVideoChunkPayloadSize = 16 * 1024;
// Identifies Windows input synthesized by a remoe host. A client connected to
// a host on the same machine must not send that input back to the host.
constexpr std::uintptr_t kInjectedInputMarker =
    static_cast<std::uintptr_t>(UINT64_C(0x524D4F45494E5054)); // "RMOEINPT"

enum ClientFlags : std::uint32_t {
    kClientClipboardText = 1u << 0,
    kClientStreamStatus = 1u << 1,
    kClientLowLatencyVideo = 1u << 2,
    kClientCursorState = 1u << 3,
    // The client understands DisplayModesHeader and can ask for a resolution
    // with InputType::SetDisplayResolution. The host only sends the mode report
    // - and only honours the request - for clients that set this, so an older
    // client (Android or the web one) never sees a message it cannot parse.
    kClientDisplayModes = 1u << 4,
    // The client understands CodecSupportHeader and reports the codec it picked with
    // InputType::SetVideoCodec, immediately after ClientConfig.
    //
    // ★ Only such a client is waited for (the host allows a short window between ClientConfig and
    // building the encoder). An older client keeps connecting with the default codec and **pays no
    // added latency at all** — which is the reason this is a capability bit rather than a change to
    // ClientConfig: a new field there would change `header_size` and reject every older client.
    kClientCodecSelection = 1u << 5,
};

/** Hard limits for the clipboard-history message, mirrored by the client decoder. */
constexpr std::uint32_t kMaxClipboardHistoryEntries = 50;
constexpr std::size_t kMaxClipboardHistoryBytes = 10u * 1024u * 1024u;

enum CursorFlags : std::uint32_t {
    kCursorVisible = 1u << 0,
    kCursorEmbeddedInVideo = 1u << 1,
    kCursorInsideOutput = 1u << 2,
};

enum FrameFlags : std::uint32_t {
    kFrameKey = 1u << 0,
};

enum class VideoRateControl : std::uint32_t {
    Cbr = 0,
    FixedQuality = 1,
};

enum class InputType : std::uint16_t {
    MouseMove = 1,
    MouseLeft = 2,
    MouseRight = 3,
    MouseMiddle = 4,
    MouseX1 = 5,
    MouseX2 = 6,
    MouseWheel = 7,
    MouseHorizontalWheel = 8,
    Keyboard = 9,
    RequestKeyFrame = 10,
    MouseMoveRelative = 11,
    RequestCursorState = 12,
    // 13 is reserved for SelectDisplay (switch which screen is captured; see the
    // multi-screen design notes) so the two features do not collide when that
    // one lands.
    //
    // value1 = width, value2 = height. The host applies it to the VIRTUAL
    // display only: that one is ours to size, whereas a physical panel is the
    // system's to size and is never touched from here. It is a request, not a
    // command - a size the driver does not offer is refused and logged, and the
    // client learns what is available from DisplayModesHeader.
    SetDisplayResolution = 14,
    // value1 = a **bit mask** of the codecs this client is willing to decode
    // (kCodecBitAv1 | kCodecBitH265 | kCodecBitH264).
    //
    // ★ It has to arrive **before the host builds this session's encoder**, which is why the client
    // sends it right after ClientConfig and why the host only waits for it when the client set
    // kClientCodecSelection. Switching codec mid-session would mean renegotiating the SDP, so the
    // client treats a change as "applies to the next connection" instead.
    //
    // A **set** rather than one codec, because that is what the client actually knows; it lets the
    // same message mean "pick the best of these" (mask with several bits) or "I insist on exactly
    // this one" (mask with one bit), without a second message or a mode flag.
    //
    // The host answers with CodecSupportHeader (what it can encode) and then announces what it
    // settled on in StreamHeader.codec — the client never has to assume its request was honoured.
    ReportVideoCodecs = 15,
    // value1 = a **bit mask** of the telemetry streams this client wants the host to produce.
    //
    // Unlike the capability bits in ClientConfig, which are fixed for the whole session, this is
    // sent **whenever the need changes**: the client turns a stream on when the panel showing it
    // opens and off when it closes. That is the whole point of having it — a client that is not
    // displaying the encoding time should not make the host measure it, and a capability bit fixed
    // at connect time cannot express "not right now".
    //
    // The host answers with the corresponding StreamStatus frames, and sends nothing at all while
    // the mask is zero. ★ Older hosts do not know this type and would end the session over an
    // unrecognised input event, so a client must only send it once it has seen a StreamStatus whose
    // header_size proves the host understands the appended fields.
    SetTelemetry = 16,
    // value1 = 1 asks the host to **keep** the virtual display up for the rest of
    // this session; value1 = 0 withdraws that request. `flags` must be 0.
    //
    // ★ Why this exists: with a physical monitor attached, --manage-vdd takes the
    // virtual display down - that is the whole point of it - so a client whose
    // operator is away from the machine cannot reach the virtual desktop at all.
    // The physical screen is what the host keeps capturing, and at 3440x1440 the
    // phone sees a desktop built for a monitor nobody is sitting in front of.
    // This message is the client saying "I am away; give me the virtual screen".
    //
    // ★★ It must be a HELD state, not a one-shot action. The policy runs every two
    // seconds and would take the display straight back down (measured: the
    // decision is `Disable` for as long as a physical screen is present), so a
    // request that merely started the device would be undone before the client
    // could see anything. The request therefore suppresses the disable branch
    // until it is withdrawn.
    //
    // ★★ It is scoped to the SESSION - it does not survive the connection. That is
    // deliberate on two counts: the operator wants a host sitting alone with a
    // physical monitor to go back to following the monitor (the whole point of
    // 0.8.8's idle watchdog), and a request with no owner left to withdraw it
    // would be a standing exception nobody remembers making.
    //
    // ★ Older hosts END THE SESSION over an unrecognised input type (see
    // SetTelemetry above), so a client must only ever send this once the host has
    // announced that it understands it - DisplayModesHeader.flags carries
    // kDisplayModesVirtualRequest for exactly that purpose.
    RequestVirtualDisplay = 17,
    // value1 = 1 asks the host to **compose the system cursor into the video frame**;
    // value1 = 0 asks it not to. `flags` and `value2` must be 0.
    //
    // ★ Why the client gets a say at all: the two ends must not both draw a pointer. This
    // client normally draws its own (it walks the pointer from the touches, which is what makes
    // a headless desktop usable on a phone), and a system cursor painted into the frame as well
    // shows up as a **second** pointer - reported 2026-09-30 as "两个都有", visible whenever
    // dragging a window. But when the user turns the virtual pointer off, the frame has to carry
    // the real one instead, because DXGI's desktop texture does not contain it.
    //
    // ★★ Deliberately NOT a ClientConfig capability bit. An older host validates that flag list
    // and **rejects the whole config** over an unknown bit (measured 0.7.29: "the client cannot
    // connect at all"), so a new bit there can only ever be added at the cost of every older
    // host. A message sent after the session is up has no such cost - and a client that never
    // sends it leaves the host on its historical behaviour, which is what an old client gets.
    //
    // ★ The host's behaviour when this is NEVER sent stays per-back end: GDI has composed the
    // cursor by default since it was written (DrawIconEx), Desktop Duplication has never done it.
    // "Nobody said anything" must keep meaning exactly that, or this change would repaint the
    // pointer for every existing client.
    //
    // ★ A client must only send it once the host announced kDisplayModesCursorCompositing -
    // an unrecognised input type ends the session (see SetTelemetry).
    SetCursorCompositing = 18,
    // value1 = 1 asks the host to send its clipboard history (newest first) and to keep it
    // updated while the panel is open; value1 = 0 withdraws the subscription. `flags` must be 0.
    //
    // ★ The list is host->client only. This request exists so the client can subscribe **after**
    // ClientConfig: a capability bit there cannot be added without older hosts rejecting the whole
    // config. The client only sends this after seeing kDisplayModesClipboardHistory.
    //
    // ★ Non-fatal like SetDisplayResolution: an unexpected value is a newer client, not a broken
    // peer, so it is ignored rather than ending the session.
    RequestClipboardHistory = 19,
    // value1 = 1 asks the host to send Ctrl+Alt+Del (a SAS) to the host session;
    // `value2` and `flags` must be 0. It is an ACTION, not a held state.
    //
    // ★ What this is for: on the Windows logon/lock screen, Ctrl+Alt+Del is the only
    // documented way to reach the "switch user / change password / sign out" menu, and
    // the host cannot synthesize it with SendInput at all - Windows swallows
    // Ctrl+Alt+Del from user mode by design. The supported call is sas.dll!SendSAS,
    // which only a service (or a uiAccess process) may use, and which additionally
    // needs HKLM\...\Policies\System\SoftwareSASGeneration to be non-zero. Parsec does
    // exactly this (pservice.exe imports SendSAS and reads that value).
    //
    // ★ A client must only send it after seeing kDisplayModesSecureDesktop, because
    // an older host ends the session over an unrecognised input type.
    SendSas = 20,
    // ★★★ RDP-based remote unlock (remoe-RDP远程解锁-实施方案.md).
    //
    // value1 = bitmask of the methods the client understands (kUnlockViaRdp below);
    // value2 and flags must be 0. It is an ACTION, not a held state.
    //
    // WHY RDP AND NOT A DRIVER: SendInput is refused on Winlogon (measured 2026-10-23, ten
    // forms plus two thread arrangements, all ERROR_ACCESS_DENIED), so the only user-mode path
    // that reaches a locked screen is RDP - which needs no driver, no signing, and no
    // testsigning. Verified on this machine 2026-10-25: an RDP logon lands directly on an
    // unlocked desktop, and `tscon <id> /dest:console` hands the session back to the physical
    // console KEEPING IT UNLOCKED.
    //
    // ★ The host needs a stored account password for this. The client stores it once with
    //   InputType::UnlockCredential; the host protects it with DPAPI machine scope.
    //
    // ★ A client must only send it after seeing kDisplayModesRemoteUnlock, because an older
    //   host ends the session over an unrecognised input type.
    RequestRemoteUnlock = 21,
    // ★ REMOVED FROM THIS ENUM (see kUnlockCredentialMagic below).
    //
    // The credential carries a payload, and the InputEvent path has no payload: on_control delivers
    // a fixed-size event and on_binary dispatches on a magic. Splitting it into "event then body"
    // would be two messages with a race between them - and a credential arriving for the wrong
    // request is worse than a credential that fails cleanly. So it travels as its own binary message
    // with its own magic, exactly like TextInputHeader, which is a pattern this project has already
    // validated in production.
    //
    // 22 is left unused on purpose so the two enums never look interchangeable.

    // ★★★ Lock the PC. value1 = 1; value2 and flags must be 0.
    //
    // WHY THIS EXISTS: the client used to lock the screen by sending the Win+L chord as four
    // separate Keyboard events. That is unreliable by construction - Windows acts on the chord only
    // while the modifier is genuinely held, and the events travel over a network where the gap
    // between "Win down" and "L down" is whatever the link happens to deliver. Measured 2026-10-25:
    // the host saw Win down, then L down, then L up 11 ms later, then Win up 3.2 s after that - and
    // the machine typed a stray "L" instead of locking. Widening the client-side gaps helped the
    // happy path but cannot fix it in principle: the timing depends on the network, not on us.
    //
    // `LockWorkStation()` is the documented call for exactly this and cannot half-fire. The host is
    // already SYSTEM in the interactive session, which is where the call has to happen for the
    // session that is actually being viewed.
    LockWorkstation = 23,
};

// What the host can do about unlocking. Sent in the DisplayModes capability bits as
// kDisplayModesRemoteUnlock, and echoed in the unlock status message.
constexpr std::uint16_t kUnlockViaRdp = 1u << 0;

// ★ RemoteUnlockState is declared further down, next to RemoteUnlockStateHeader (the message that
//   carries it) — one definition, because two would be an ODR error the moment both headers are
//   included in the same translation unit.

// Bits for `InputType::SetTelemetry`'s value1. Unknown bits are masked off by the host, so a newer
// client asking for more than this host produces cannot be misread as asking for something else.
enum TelemetryFlags : std::uint32_t {
    /** Average per-frame encode time, carried in StreamStatus::encode_time_us. */
    kTelemetryEncodeTime = 1u << 0,
};

constexpr std::uint32_t kAllTelemetryFlags = kTelemetryEncodeTime;

enum InputFlags : std::uint16_t {
    kInputRelease = 1u << 0,
    kInputExtendedKey = 1u << 1,
};

enum class WebRtcSignalType : std::uint16_t {
    Description = 1,
    Candidate = 2,
    Ready = 3,
    Acknowledged = 4,
};

#pragma pack(push, 1)
struct ClientConfig {
    std::uint32_t magic = kClientConfigMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(ClientConfig);
    std::uint32_t fps_num = 60;
    std::uint32_t fps_den = 1;
    // Nominal network media rate used to configure RTP pacing. In CBR mode it
    // is also the encoder target; fixed-quality mode uses quality for encoding.
    std::uint32_t bitrate_bps = 20'000'000;
    std::uint32_t scale_percent = 100;
    std::uint32_t flags = 0;
    VideoRateControl rate_control = VideoRateControl::Cbr;
    // FixedQuality uses a 1..51 scale where a smaller value means higher quality.
    std::uint32_t quality = 0;
};

enum CodecSupportFlags : std::uint32_t {
    // The host can encode this codec at all (hardware or software).
    kCodecSupported = 1u << 0,
    // ...and on this machine it is hardware-accelerated.
    kCodecHardware = 1u << 1,
};

struct CodecSupportEntry {
    std::uint32_t codec = 0; // kCodecAv1 / kCodecH265 / kCodecH264
    std::uint32_t flags = 0; // CodecSupportFlags
};

/**
 * Host → client: "these are the codecs I can encode, and this is the one I am using".
 *
 * Sent only to clients that advertised kClientCodecSelection, right before StreamHeader. Entries
 * carry flags rather than being omitted when unusable, so the client's picker can show *why* a codec
 * is missing (unavailable here vs unsupported by the client) instead of a silently shorter list.
 */
struct CodecSupportHeader {
    std::uint32_t magic = kCodecSupportMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(CodecSupportHeader);
    std::uint32_t count = 0;   // followed by count CodecSupportEntry
    std::uint32_t current = 0; // the codec this session will actually use
};

// One bit per codec, used by InputType::ReportVideoCodecs and by HostEncoderSupport-style
// reporting. A codec's bit is 0 for anything unrecognised, so an unknown value can never accidentally
// match a real codec.
constexpr std::uint32_t kCodecBitAv1 = 1u << 0;
constexpr std::uint32_t kCodecBitH265 = 1u << 1;
constexpr std::uint32_t kCodecBitH264 = 1u << 2;

inline constexpr std::uint32_t kAllCodecBits = kCodecBitAv1 | kCodecBitH265 | kCodecBitH264;

[[nodiscard]] constexpr std::uint32_t codec_bit(std::uint32_t codec) noexcept {
    switch (codec) {
        case kCodecAv1: return kCodecBitAv1;
        case kCodecH265: return kCodecBitH265;
        case kCodecH264: return kCodecBitH264;
        default: return 0;
    }
}

// ★ Negotiation policy, in one place: AV1 → H265 → H264.
//
// It lives in the protocol header because *both* ends have to agree on it — the client uses it to
// order the list it shows, the host uses it to pick from the intersection. Two copies of "which
// codec is better" would drift the first time someone reorders one of them.
inline constexpr std::uint32_t kCodecPreferenceOrder[] = {kCodecAv1, kCodecH265, kCodecH264};
inline constexpr std::size_t kCodecPreferenceCount =
    sizeof(kCodecPreferenceOrder) / sizeof(kCodecPreferenceOrder[0]);

[[nodiscard]] constexpr bool codec_is_known(std::uint32_t codec) noexcept {
    switch (codec) {
        case kCodecAv1:
        case kCodecH265:
        case kCodecH264: return true;
        default: return false;
    }
}

[[nodiscard]] constexpr std::string_view codec_wire_name(std::uint32_t codec) noexcept {
    switch (codec) {
        case kCodecAv1: return "AV1";
        case kCodecH265: return "H265";
        case kCodecH264: return "H264";
        default: return "unknown";
    }
}

/** Human-readable form of a codec bit mask, e.g. `AV1|H265` — for negotiation logs. */
[[nodiscard]] constexpr std::string_view codec_mask_summary(std::uint32_t mask) noexcept {
    switch (mask & kAllCodecBits) {
        case 0: return "(none)";
        case kCodecBitAv1: return "AV1";
        case kCodecBitH265: return "H265";
        case kCodecBitH264: return "H264";
        case kCodecBitAv1 | kCodecBitH265: return "AV1|H265";
        case kCodecBitAv1 | kCodecBitH264: return "AV1|H264";
        case kCodecBitH265 | kCodecBitH264: return "H265|H264";
        default: return "AV1|H265|H264";
    }
}

/**
 * The best codec both sides can do, or 0 when they share none.
 *
 * "Both can" is the whole rule: a codec the client cannot decode is useless however good it is, and
 * one the host cannot encode is not on offer at all. Callers pass masks of what each side has
 * *actually* been seen to do (the host's comes from probing its encoders), so this stays a pure
 * intersection-and-rank that can be tested without a GPU, a driver or a socket.
 */
[[nodiscard]] constexpr std::uint32_t choose_shared_codec(std::uint32_t client_mask,
                                                          std::uint32_t host_mask) noexcept {
    for (const std::uint32_t candidate : kCodecPreferenceOrder) {
        const std::uint32_t bit = codec_bit(candidate);
        if (bit != 0 && (client_mask & bit) != 0 && (host_mask & bit) != 0) {
            return candidate;
        }
    }
    return 0;
}

struct StreamHeader {
    std::uint32_t magic = kStreamMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(StreamHeader);
    std::uint32_t codec = kCodecAv1;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps_num = 0;
    std::uint32_t fps_den = 1;
    // Echoes ClientConfig::bitrate_bps, including in fixed-quality mode.
    std::uint32_t bitrate_bps = 0;
    // H.264 uses the low 24 bits for profile_idc, constraint flags and level_idc.
    // AV1 leaves this field at zero.
    std::uint32_t codec_profile = 0;
    VideoRateControl rate_control = VideoRateControl::Cbr;
    std::uint32_t quality = 0;
};

struct StreamReady {
    std::uint32_t magic = kStreamReadyMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(StreamReady);
};

// Optional host-to-client telemetry, advertised with kClientStreamStatus.
// media_bitrate_bps is the encoder's current target (zero for fixed-quality).
struct StreamStatus {
    std::uint32_t magic = kStreamStatusMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(StreamStatus);
    std::uint32_t media_bitrate_bps = 0;
    std::uint64_t pacing_bitrate_bps = 0;
    // Average time one frame took to encode, in microseconds, over the last reporting interval.
    //
    // ★ Appended, never inserted, and a reader must look at header_size before touching it — a
    //   client that predates this field has to keep parsing the shorter message it knows.
    // ★ Only filled while the client subscribes to it (InputType::SetTelemetry). A client that is
    //   not showing the number should not be paying for it.
    std::uint32_t encode_time_us = 0;
};

// Optional host-to-client system cursor state, advertised with
// kClientCursorState. Coordinates are normalized to the captured output.
struct CursorState {
    std::uint32_t magic = kCursorStateMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(CursorState);
    std::uint32_t flags = 0;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t sequence = 0;
};

// Host-to-client: which resolutions the client is allowed to ask for, sent only
// to clients that advertise kClientDisplayModes.
//
// ★ Without it the client would have to guess. A DEVMODEW that names a size the
// driver does not offer is refused outright (see set_display_geometry in
// display_enum.h), so a hand-typed resolution list would silently do nothing
// for most entries. Reporting the driver's own list makes every entry in the
// panel one the host will accept, and flags says whether there is anything to
// adjust at all - a physical panel is the system's to size, and a client that
// cannot tell "not supported here" from "the host ignored me" will report a bug.
//
// `count` width/height pairs follow the header, each 32-bit little-endian, in
// the order the panel should list them (smallest first).
struct DisplayModesHeader {
    std::uint32_t magic = kDisplayModesMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(DisplayModesHeader);
    std::uint32_t flags = 0;
    // What the stream is actually sending right now, so the panel can mark the
    // current entry without waiting for a StreamHeader round trip.
    std::uint32_t current_width = 0;
    std::uint32_t current_height = 0;
    std::uint32_t count = 0;
};

enum DisplayModesFlags : std::uint32_t {
    // A virtual display is serving and its size is ours to choose.
    kDisplayModesAdjustable = 1u << 0,
    // The host understands InputType::RequestVirtualDisplay.
    //
    // ★ A GENERATION flag, not a state: every host from 0.8.9 on sets it, always.
    //
    // ★★ Load-bearing. An older host ends the session over an unrecognised input
    // type, so a client that sent the request to one would turn "give me the
    // virtual screen" into "drop my connection". The client therefore only
    // offers the entry at all once it has seen this bit.
    //
    // This message carries it because a client that could use the request is
    // already reading this one - both are gated on kClientDisplayModes - so no
    // new message and no new capability bit is needed. (Same trick as
    // StreamStatus::header_size, which tells the client whether SetTelemetry is
    // safe; see InputType above.)
    kDisplayModesVirtualRequest = 1u << 1,
    // At least one PHYSICAL screen is usable right now.
    //
    // ★ The client uses this to decide whether the "open the virtual display"
    // entry is worth showing at all. With no physical screen there is nothing to
    // escape from: either the virtual display is already serving (so
    // kDisplayModesAdjustable is set) or the policy is about to start it on its
    // own. An entry that does nothing when pressed reads as a broken feature, so
    // the client hides it instead.
    kDisplayModesPhysicalPresent = 1u << 2,
    // The host understands InputType::SetCursorCompositing.
    //
    // ★ A GENERATION flag like kDisplayModesVirtualRequest above, and for the same reason: an
    // older host ends the session over an unrecognised input type, so the client must not send
    // the request until it has seen this. Carried by this message because a client that would
    // use the request is already reading it.
    kDisplayModesCursorCompositing = 1u << 3,
    // The host understands InputType::RequestClipboardHistory and can send the
    // kClipboardHistoryMagic list (host 0.8.15+).
    //
    // ★ A GENERATION flag like the two above. It is what lets the client discover the feature
    // after ClientConfig has already gone out: an older host would reject a ClientConfig with an
    // unknown capability bit outright, so the capability cannot live there. The client asks for
    // the list only after seeing this bit, and an older host never sets it.
    kDisplayModesClipboardHistory = 1u << 4,
    // The host can follow the Windows secure desktop: while the PC is locked (or a
    // UAC prompt is up) it captures Winsta0\Winlogon instead of freezing on the last
    // Default-desktop frame, and it accepts input aimed at that desktop.
    //
    // ★ A GENERATION flag like the ones above, and load-bearing for the same reason:
    // the client must not offer "send Ctrl+Alt+Del" (InputType::SendSas) to a host
    // that would end the session over the unknown input type.
    //
    // ★ What the flag promises is deliberately narrow: SYSTEM + OpenInputDesktop +
    // SetThreadDesktop. It does NOT promise that the lock screen accepts synthetic
    // keystrokes - that depends on the OS build and is measured, not assumed. The
    // client is told what actually happened through the normal video stream (the
    // lock screen becomes visible instead of a frozen frame).
    kDisplayModesSecureDesktop = 1u << 5,
    // The host can unlock the PC itself over RDP and hand the session back to the physical
    // console (InputType::RequestRemoteUnlock + UnlockCredential).
    //
    // ★ A GENERATION flag, and load-bearing: the client must not send RequestRemoteUnlock or
    //   UnlockCredential to a host that would end the session over the unknown input type.
    //
    // ★ What the flag promises: the host has the code path (cmdkey + mstsc + tscon) and will
    //   try. It does NOT promise success on every machine - RDP must be enabled and the stored
    //   credential must still be valid. The result is reported through RemoteUnlockState, and
    //   this host reports it honestly rather than pretending the screen was unlocked.
    kDisplayModesRemoteUnlock = 1u << 6,
};

// Host-to-client: the screens the client may switch the capture to, sent only to
// clients that advertise kClientDisplayModes.
//
// ★ Every entry carries the DEVICE INSTANCE ID rather than an index or a
// `\\.\DISPLAYnn`: those two are unstable names, and a client that stored one
// would ask for the wrong screen after the next topology change. The client
// sends the id back verbatim in a SelectDisplayHeader and the host re-resolves
// it at that moment.
//
// `count` entries follow the header, each DisplayTargetEntry immediately
// followed by its two UTF-8 strings (instance id, then description), so a reader
// walks the payload front to back.
struct DisplayTargetsHeader {
    std::uint32_t magic = kDisplayTargetsMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(DisplayTargetsHeader);
    std::uint32_t count = 0;
};

struct DisplayTargetEntry {
    std::uint32_t instance_id_size = 0;
    std::uint32_t description_size = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t flags = 0;
};

enum DisplayTargetFlags : std::uint32_t {
    // The screen the host is capturing right now.
    kDisplayTargetCurrent = 1u << 0,
};

// Client-to-host: switch the captured screen. `payload_size` bytes of UTF-8
// instance id follow the header.
struct SelectDisplayHeader {
    std::uint32_t magic = kSelectDisplayMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(SelectDisplayHeader);
    std::uint32_t payload_size = 0;
    std::uint32_t sequence = 0;
};

// Longest instance id accepted from a client (`Root\Parsec\VDA` is 15 chars;
// this leaves room for a nested PCI path without letting a peer send a megabyte).
constexpr std::uint32_t kMaxDisplayInstanceIdSize = 256;

// One unordered, non-retransmitted low-latency video-channel message. Frames
// are split into fixed-size chunks below common SCTP message-size limits.
struct VideoChunkHeader {
    std::uint32_t magic = kVideoChunkMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(VideoChunkHeader);
    std::uint32_t flags = 0;
    std::uint64_t frame_number = 0;
    std::uint64_t timestamp_us = 0;
    std::uint32_t frame_size = 0;
    std::uint32_t chunk_offset = 0;
};

struct ClockSyncRequest {
    std::uint32_t magic = kClockSyncMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(ClockSyncRequest);
    std::uint32_t sequence = 0;
    std::uint32_t reserved = 0;
    std::uint64_t client_send_us = 0;
};

struct ClockSyncResponse {
    std::uint32_t magic = kClockSyncMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(ClockSyncResponse);
    std::uint32_t sequence = 0;
    std::uint32_t reserved = 0;
    std::uint64_t client_send_us = 0;
    std::uint64_t host_receive_us = 0;
    std::uint64_t host_send_us = 0;
};

// Client-to-host input message. MouseMove values are normalized to 0..65535;
// MouseMoveRelative values are signed mouse deltas. Keyboard value1 is a
// Windows scan code; value2 is unused.
struct InputEvent {
    std::uint32_t magic = kInputMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(InputEvent);
    InputType type = InputType::MouseMove;
    std::uint16_t flags = 0;
    std::int32_t value1 = 0;
    std::int32_t value2 = 0;
    std::uint32_t sequence = 0;
};

// Bidirectional UTF-8 clipboard text. The payload immediately follows this
// header and is not NUL-terminated. Clipboard images/files are deliberately
// excluded so a peer cannot accidentally transfer an unbounded object.
struct ClipboardHeader {
    std::uint32_t magic = kClipboardMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(ClipboardHeader);
    std::uint32_t payload_size = 0;
    std::uint32_t sequence = 0;
};

// Host-to-client clipboard history, newest first. Payload immediately follows this header and is
// a sequence of entries:
//
//   [u32 text_size][u64 timestamp_ms][text_size bytes of UTF-8, not NUL-terminated]
//
// The entry count is derived from payload_size (never trusted as a separate number, so a
// truncated message cannot make a decoder loop). `payload_size` is bounded by
// kMaxClipboardHistoryBytes and the count by kMaxClipboardHistoryEntries.
//
// ★ Separate magic from ClipboardHeader: a client that only knows the current-text message must
//   not mistake a history list for text. The host only sends this after seeing
//   kClientClipboardHistory in ClientConfig.
struct ClipboardHistoryHeader {
    std::uint32_t magic = kClipboardHistoryMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(ClipboardHistoryHeader);
    std::uint32_t payload_size = 0;
    std::uint32_t entry_count = 0;
    std::uint32_t sequence = 0;
};

// Client-to-host UTF-8 text input. Injected with SendInput's KEYEVENTF_UNICODE so
// characters the scan-code path cannot express (CJK, emoji) still reach the
// focused control. `backspaces` VK_BACK presses are emitted first so a client can
// mirror a text field that was edited or shortened. The UTF-8 payload follows the
// header and is not NUL-terminated.
struct TextInputHeader {
    std::uint32_t magic = kTextInputMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(TextInputHeader);
    std::uint32_t backspaces = 0;
    std::uint32_t payload_size = 0;
    std::uint32_t sequence = 0;
};

// Client -> host: the Windows account password used by the RDP unlock.
//
// Wire shape: this header, then the body `UTF-8(user) 0x00 UTF-8(password)`. The NUL separator is
// unambiguous because neither a user name nor a password may contain U+0000.
//
// ★★ It travels as its own binary message, NOT as an InputEvent with a payload. The InputEvent path
//   has no payload: on_control delivers a fixed-size event and on_binary dispatches on a magic.
//   Splitting it into "event, then body" would be two messages with a race between them, and a
//   credential arriving for the wrong request is worse than one that fails cleanly.
//
// ★ Never logged, never echoed back. Validated with LogonUser before being stored, because an
//   invalid credential would otherwise only fail later, at the lock screen, with no way to say why.
constexpr std::uint32_t kUnlockCredentialMagic = 0x434c4e55; // "UNLC"
constexpr std::uint32_t kMaxUnlockCredentialSize = 4 * 1024;

struct UnlockCredentialHeader {
    std::uint32_t magic = kUnlockCredentialMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(UnlockCredentialHeader);
    std::uint32_t payload_size = 0;   // bytes of "user\0password" that follow
    std::uint32_t sequence = 0;
    // ★ 4 bytes of explicit padding so the wire size is 20, matching the Android side's
    //   UNLOCK_CREDENTIAL_HEADER_SIZE. Without it this struct is 16 bytes (the file is under
    //   `#pragma pack(push, 1)`), and the very first real message was rejected with
    //   "unlock: REJECTED credential message (bad size/version)" - measured 2026-10-25 22:26:31,
    //   trace showed size=51 where the host expected 47.
    //
    //   ★ The padding is written out instead of relying on alignment because THE TWO SIDES MUST
    //     AGREE ON A NUMBER. A struct whose size depends on compiler layout rules is exactly how
    //     this broke; `static_assert` below pins it.
    std::uint32_t reserved = 0;
};

// Host -> client: how an unlock attempt is going.
//
// Sent over the control channel as a binary message so the client can show progress without a new
// InputType. `state`/`detail_code` mirror RemoteUnlockState; `detail_code` is a small enum rather
// than free text so the client can localise the message and the host does not have to ship UI
// strings.
constexpr std::uint32_t kRemoteUnlockStateMagic = 0x53524c55; // "ULRS"

enum class RemoteUnlockState : std::uint16_t {
    Idle = 0,
    Starting = 1,          // credential staged, launching the RDP client
    AwaitingSession = 2,   // waiting for the RDP session to appear
    HandingBack = 3,      // running tscon
    Restoring = 4,        // restoring display modes / audio endpoint
    Done = 5,
    Failed = 6,
};

// Why an attempt failed, so the client can show something specific.
enum class RemoteUnlockDetail : std::uint16_t {
    None = 0,
    NoCredential = 1,      // nothing stored yet - the normal first run
    StoredCredentialBad = 2,  // DPAPI blob could not be decrypted (machine key changed)
    CredentialRejected = 3,   // LogonUser refused it
    RdpDisabled = 4,
    RdpLaunchFailed = 5,
    RdpSessionTimeout = 6,
    TsconFailed = 7,
    AlreadyRunning = 8,
    // ★ The PC is not locked, so there is nothing to unlock. Reported as a failure so the client
    //   shows one clear message instead of silently doing nothing, but it is the normal outcome of
    //   pressing the button while already at the desktop - no set of conditions makes it an error.
    NotLocked = 9,
    // ★ The PC is locked and RDP could take over, but an RDP session ALREADY exists (someone else
    //   is connected, or a previous attempt left one). Taking it over would fight that session.
    SessionBusy = 10,
};

struct RemoteUnlockStateHeader {
    std::uint32_t magic = kRemoteUnlockStateMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(RemoteUnlockStateHeader);
    RemoteUnlockState state = RemoteUnlockState::Idle;
    RemoteUnlockDetail detail = RemoteUnlockDetail::None;
    std::uint16_t reserved = 0;
    // ★ Explicit padding to the 20 bytes the Android codec expects (RemoteUnlockStateCodec.SIZE).
    //   Field-wise this struct is 14 bytes under `#pragma pack(push, 1)`; the wire size is a contract,
    //   so it is spelled out and pinned by the static_assert below rather than left to layout.
    std::uint32_t reserved2 = 0;
    std::uint16_t reserved3 = 0;
};

// Builds the wire message for one unlock progress report.
//
// Kept next to the header so the layout lives in exactly one place - the client decodes these
// fields positionally, and a mismatch here shows up as a client that never believes the unlock
// finished rather than as a compile error.
inline RemoteUnlockStateHeader make_remote_unlock_state(RemoteUnlockState state,
                                                        RemoteUnlockDetail detail) {
    RemoteUnlockStateHeader header;
    header.state = state;
    header.detail = detail;
    return header;
}

// Framing used only during the TCP bootstrap that precedes the video stream.
// value/metadata contain SDP+type or candidate+mid respectively.
struct WebRtcSignalHeader {
    std::uint32_t magic = kWebRtcSignalMagic;
    std::uint16_t version = kVersion;
    std::uint16_t header_size = sizeof(WebRtcSignalHeader);
    WebRtcSignalType type = WebRtcSignalType::Description;
    std::uint16_t reserved = 0;
    std::uint32_t value_size = 0;
    std::uint32_t metadata_size = 0;
};
#pragma pack(pop)

static_assert(sizeof(ClientConfig) == 36);
static_assert(sizeof(StreamHeader) == 44);
static_assert(sizeof(StreamReady) == 8);
// ★ 24, not 20: StreamStatus::encode_time_us was appended in 0.8.7. The assert is what makes an
//   accidental reorder or an unpadded insert a compile error instead of a silently mismatched wire
//   format — and it is also the number an older client is expected to *not* see (a client reads
//   header_size first, and a 20 tells it the field is absent).
static_assert(sizeof(StreamStatus) == 24);
static_assert(sizeof(CursorState) == 24);
static_assert(sizeof(DisplayModesHeader) == 24);
static_assert(sizeof(DisplayTargetsHeader) == 12);
static_assert(sizeof(DisplayTargetEntry) == 20);
static_assert(sizeof(SelectDisplayHeader) == 16);
static_assert(sizeof(VideoChunkHeader) == 36);
static_assert(sizeof(ClockSyncRequest) == 24);
static_assert(sizeof(ClockSyncResponse) == 40);
static_assert(sizeof(InputEvent) == 24);
static_assert(sizeof(ClipboardHeader) == 16);
static_assert(sizeof(ClipboardHistoryHeader) == 20);
// ★★★ These two are the wire contract with the Android client, and they were WRONG on the first
//     attempt: UnlockCredentialHeader came out 16 bytes here while Android sent 20, and the host
//     rejected every credential with "bad size/version". Pinning both sizes means a layout change
//     is a compile error rather than a feature that silently does nothing.
static_assert(sizeof(UnlockCredentialHeader) == 20);
static_assert(sizeof(RemoteUnlockStateHeader) == 20);
static_assert(sizeof(TextInputHeader) == 20);
static_assert(sizeof(WebRtcSignalHeader) == 20);

} // namespace remoe::protocol
