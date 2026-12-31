#include "adaptive_resolution.h"
#include "client_input_sender.h"
#include "client_options.h"
#include "clipboard.h"
#include "file_download.h"
#include "file_clipboard.h"
#include "paired_client_wire.h"
#if REMOE_ENABLE_SYSTEM_AUDIO
#include "windows_audio.h"
#endif
#include "frame_age.h"
#include "launcher_window.h"
#include "protocol.h"
#include "video_chunk_assembler.h"
#include "video_decoder.h"
#include "video_recovery_watchdog.h"
#include "vpl_decoder.h"
#include "video_window.h"
#include "webrtc_websocket_signaling.h"

#include <Windows.h>
#include <commdlg.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

class ClientDiagnosticLog {
public:
    ClientDiagnosticLog() noexcept {
        try {
            std::wstring base(32768, L'\0');
            const DWORD length = GetEnvironmentVariableW(
                L"LOCALAPPDATA", base.data(), static_cast<DWORD>(base.size()));
            std::filesystem::path directory;
            if (length > 0 && length < base.size()) {
                base.resize(length);
                directory = std::filesystem::path(base) / L"Remoe" / L"logs";
            } else {
                directory = std::filesystem::current_path();
            }
            std::filesystem::create_directories(directory);
            path_ = directory / L"remoe-client.log";
            stream_.open(path_, std::ios::out | std::ios::trunc);
        } catch (...) {
        }
    }

    void write(std::string_view message) noexcept {
        try {
            std::lock_guard lock(mutex_);
            if (!stream_) return;
            const auto now = std::chrono::system_clock::now();
            const std::time_t value = std::chrono::system_clock::to_time_t(now);
            std::tm local{};
            localtime_s(&local, &value);
            const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                now.time_since_epoch()).count() % 1000;
            stream_ << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << '.'
                    << std::setfill('0') << std::setw(3) << milliseconds
                    << " [thread " << GetCurrentThreadId() << "] " << message << '\n';
            stream_.flush();
        } catch (...) {
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::mutex mutex_;
    std::ofstream stream_;
    std::filesystem::path path_;
};

ClientDiagnosticLog& diagnostic_log() {
    static ClientDiagnosticLog log;
    return log;
}

const char* state_name(remoe::WebRtcTransport::State state) noexcept {
    using State = remoe::WebRtcTransport::State;
    switch (state) {
    case State::New: return "new";
    case State::Connecting: return "connecting";
    case State::Connected: return "connected";
    case State::Disconnected: return "disconnected";
    case State::Failed: return "failed";
    case State::Closed: return "closed";
    }
    return "unknown";
}

const char* ice_state_name(remoe::WebRtcTransport::IceState state) noexcept {
    using State = remoe::WebRtcTransport::IceState;
    switch (state) {
    case State::New: return "new";
    case State::Checking: return "checking";
    case State::Connected: return "connected";
    case State::Completed: return "completed";
    case State::Failed: return "failed";
    case State::Disconnected: return "disconnected";
    case State::Closed: return "closed";
    }
    return "unknown";
}

void print_help() {
    constexpr const char* help =
        "remoe_client - low-latency remote desktop viewer\n\n"
        "Usage: remoe_client [options]\n"
        "  --fps <1-240>     Requested frame rate (default: 60)\n"
        "  --bitrate <Mbps>  Requested CBR bitrate (default: 20)\n"
        "  --quality <1-51>  Use fixed quality; smaller is higher quality (default: 28)\n"
        "  --scale <10-100>  Requested encoding resolution percent (default: 100)\n"
        "  --video-mode <low-latency|weak-network>  CBR only in weak-network mode\n"
        "  --audio-bitrate <6-510>  Request system-audio playback at this bitrate (kbps)\n"
        "  --file-clipboard <on|off>  Allow negotiated file clipboard and downloads (default: off)\n"
        "  --signal-url <invite-url>  Connect with an invite URL\n"
#if REMOE_ENABLE_PAIRED_DIRECT
        "  --host <address> --direct-key-file <path> [--port <1-65535>]  Authenticated direct connection (default: 5000)\n"
#endif
        "  --codec <av1|h265|h264>  Insist on one codec (default: host picks the best)\n"
        "  --list-decoders   Report which codecs this machine can decode, then exit\n"
        "Without --signal-url or --host, the session launcher is shown.\n"
        "  --help            Show this help\n";
    MessageBoxA(nullptr, help, "remoe client", MB_OK | MB_ICONINFORMATION);
}

void validate_stream_header(const remoe::protocol::StreamHeader& header) {
    if (header.magic != remoe::protocol::kStreamMagic ||
        header.version != remoe::protocol::kVersion ||
        header.header_size != sizeof(header)) {
        throw std::runtime_error("host sent an incompatible stream header");
    }
    // ★ Dispatch by codec instead of hard-coding AV1. The old check was
    //     header.codec != kCodecAv1 || header.codec_profile != 0
    // which rejected H265 and H264 outright — and demanding profile == 0 was wrong even in
    // principle, because for H264 that field is a packed profile/level. The host fills it only
    // for its x264 variant; the hardware paths leave it 0. (Android relaxed the same check for
    // H264 in 0.7.4; this is the client-side half of that.)
    if (!remoe::video_codec_from_wire(header.codec).has_value()) {
        throw std::runtime_error("host stream uses a codec this client does not know");
    }
    const bool cbr = header.rate_control == remoe::protocol::VideoRateControl::Cbr &&
        header.bitrate_bps >= 1'000'000u && header.quality == 0;
    const bool fixed_quality =
        header.rate_control == remoe::protocol::VideoRateControl::FixedQuality &&
        header.bitrate_bps >= 1'000'000u &&
        header.quality >= 1 && header.quality <= 51;
    if (!cbr && !fixed_quality) {
        throw std::runtime_error("host sent invalid video rate-control parameters");
    }
    if (header.width == 0 || header.height == 0 || header.width > 16384 || header.height > 16384) {
        throw std::runtime_error("host sent an invalid video resolution");
    }
}

struct EncodedFrame {
    std::vector<std::uint8_t> payload;
    std::uint64_t frame_number = 0;
    std::uint64_t timestamp_us = 0;
    bool key_frame = false;
    bool reset_decoder = false;
};

class FrameAgeTracker {
public:
    void observe_sync(const remoe::protocol::ClockSyncResponse& response,
                      std::uint64_t client_receive_us) noexcept {
        if (response.host_send_us < response.host_receive_us ||
            client_receive_us < response.client_send_us) return;
        const std::uint64_t round_trip = client_receive_us - response.client_send_us;
        const std::uint64_t host_processing =
            response.host_send_us - response.host_receive_us;
        if (round_trip < host_processing) return;
        const std::uint64_t network_round_trip = round_trip - host_processing;
        const auto max_signed = static_cast<std::uint64_t>(
            (std::numeric_limits<std::int64_t>::max)());
        if (response.client_send_us > max_signed || client_receive_us > max_signed ||
            response.host_receive_us > max_signed || response.host_send_us > max_signed) return;

        const std::int64_t offset = (
            static_cast<std::int64_t>(response.host_receive_us) -
                static_cast<std::int64_t>(response.client_send_us) +
            static_cast<std::int64_t>(response.host_send_us) -
                static_cast<std::int64_t>(client_receive_us)) / 2;
        std::lock_guard lock(mutex_);
        samples_.push_back({network_round_trip, offset});
        if (samples_.size() > 8) samples_.pop_front();
        const auto best = std::min_element(samples_.begin(), samples_.end(),
            [](const SyncSample& lhs, const SyncSample& rhs) {
                return lhs.network_round_trip_us < rhs.network_round_trip_us;
            });
        host_minus_client_us_ = best->host_minus_client_us;
        synchronized_ = true;
    }

    [[nodiscard]] double relative_age_ms(std::uint64_t host_timestamp_us) const noexcept {
        std::lock_guard lock(mutex_);
        if (!synchronized_) return 0.0;
        return remoe::frame_age_ms_from_rtp_timestamp(
            now_us_signed() + host_minus_client_us_, host_timestamp_us);
    }

    static std::uint64_t now_us() noexcept {
        return static_cast<std::uint64_t>(now_us_signed());
    }

private:
    struct SyncSample {
        std::uint64_t network_round_trip_us;
        std::int64_t host_minus_client_us;
    };

    static std::int64_t now_us_signed() noexcept {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    mutable std::mutex mutex_;
    std::deque<SyncSample> samples_;
    std::int64_t host_minus_client_us_ = 0;
    bool synchronized_ = false;
};

using ClientWire = remoe::paired_client_wire::ClientControl;

bool usable(remoe::paired_wire::Result result) {
    return result == remoe::paired_wire::Result::Pass || result == remoe::paired_wire::Result::Rewrite;
}

// Keep the existing v11 producers unchanged. Only the negotiated session crosses this boundary.
template <class Packet>
bool send_packet(remoe::WebRtcTransport& transport, ClientWire& wire, Packet packet) {
    std::span bytes(reinterpret_cast<std::uint8_t*>(&packet), sizeof(packet));
    return usable(wire.send(bytes)) && transport.send_binary(bytes);
}

bool send_clock_sync(remoe::WebRtcTransport& transport, ClientWire& wire, std::uint32_t sequence) {
    remoe::protocol::ClockSyncRequest request;
    request.sequence = sequence;
    request.client_send_us = FrameAgeTracker::now_us();
    return send_packet(transport, wire, request);
}

bool send_clipboard_text(remoe::WebRtcTransport& control, ClientWire& wire, std::string_view text,
                         std::uint32_t sequence) {
    auto message = remoe::make_clipboard_message(text, sequence);
    return usable(wire.send(message)) && control.send_binary(message);
}

class EncodedFrameQueue {
public:
    enum class PushResult {
        Queued,
        Dropped,
        RequestKeyFrame,
        Stopped,
    };

    EncodedFrameQueue(std::size_t max_bytes, std::size_t max_frames)
        : max_bytes_(max_bytes), max_frames_(max_frames) {}

    PushResult push(EncodedFrame frame) {
        std::lock_guard lock(mutex_);
        if (stopped_) return PushResult::Stopped;

        const bool key_frame = frame.key_frame;
        if (waiting_for_key_frame_) {
            if (!key_frame) {
                ++dropped_frames_;
                return PushResult::Dropped;
            }
            frame.reset_decoder = true;
            waiting_for_key_frame_ = false;
            diagnostic_log().write("Decoder queue recovered at key frame=" +
                std::to_string(frame.frame_number) + ", dropped_frames=" +
                std::to_string(dropped_frames_));
            std::cerr << "Decoder queue recovered at key frame "
                      << frame.frame_number << " after dropping "
                      << dropped_frames_ << " frames\n";
            dropped_frames_ = 0;
        }

        if (!frames_.empty() &&
            (queued_bytes_ + frame.payload.size() > max_bytes_ ||
             frames_.size() >= max_frames_)) {
            const std::size_t cleared_frames = frames_.size();
            const std::size_t cleared_bytes = queued_bytes_;
            dropped_frames_ += frames_.size();
            frames_.clear();
            queued_bytes_ = 0;
            waiting_for_key_frame_ = true;
            diagnostic_log().write("Decoder queue overflow: cleared_frames=" +
                std::to_string(cleared_frames) + ", incoming_bytes=" +
                std::to_string(frame.payload.size()) + ", queued_bytes=" +
                std::to_string(cleared_bytes));
            std::cerr << "Decoder queue overflow; dropping old GOP and waiting for a key frame\n";
            if (!key_frame) {
                ++dropped_frames_;
                return PushResult::RequestKeyFrame;
            }
            frame.reset_decoder = true;
            waiting_for_key_frame_ = false;
            dropped_frames_ = 0;
        }

        queued_bytes_ += frame.payload.size();
        frames_.push_back(std::move(frame));
        condition_.notify_one();
        return PushResult::Queued;
    }

    bool pop(EncodedFrame& frame, const std::atomic_bool& running) {
        std::unique_lock lock(mutex_);
        condition_.wait(lock, [&] { return stopped_ || !frames_.empty() || !running; });
        if (!running || frames_.empty()) return false;
        frame = std::move(frames_.front());
        queued_bytes_ -= frame.payload.size();
        frames_.pop_front();
        return true;
    }

    bool waiting_for_key_frame() {
        std::lock_guard lock(mutex_);
        return waiting_for_key_frame_;
    }

    void recover_at_next_key_frame() {
        std::lock_guard lock(mutex_);
        if (stopped_ || waiting_for_key_frame_) return;
        dropped_frames_ += frames_.size();
        frames_.clear();
        queued_bytes_ = 0;
        waiting_for_key_frame_ = true;
    }

    void stop() {
        std::lock_guard lock(mutex_);
        stopped_ = true;
        condition_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<EncodedFrame> frames_;
    std::size_t queued_bytes_ = 0;
    std::size_t dropped_frames_ = 0;
    const std::size_t max_bytes_;
    const std::size_t max_frames_;
    bool waiting_for_key_frame_ = false;
    bool stopped_ = false;
};

class PipelineState {
public:
    void fail(std::exception_ptr error, EncodedFrameQueue& queue,
              remoe::VideoWindow& window) {
        {
            std::lock_guard lock(mutex_);
            if (!error_) error_ = std::move(error);
        }
        queue.stop();
        window.request_close();
    }

    void rethrow_if_failed() {
        std::exception_ptr error;
        {
            std::lock_guard lock(mutex_);
            error = error_;
        }
        if (error) std::rethrow_exception(error);
    }

private:
    std::mutex mutex_;
    std::exception_ptr error_;
};

void decode_frames(remoe::VideoWindow& window, EncodedFrameQueue& queue,
                   PipelineState& pipeline, FrameAgeTracker& frame_age,
                   remoe::VideoCodec codec, std::uint32_t stream_width,
                   std::uint32_t stream_height, bool weak_network,
                   const std::function<void()>& frame_decoded) {
    try {
        bool first_frame_presented = false;
        // ★ The backend is chosen by the factory instead of naming a class here. That is the
        // seam that lets the client use a decoder this machine actually has — P2 puts NVIDIA
        // NvDecoder ahead of oneVPL. Before it, the decoder was hard-wired to Intel in
        // exactly this one place, which is why an NVIDIA-only machine could not decode at all.
        const auto create_decoder = [&] {
            // ★★ Pass the host's declared frame size through. The Media Foundation decoder
            // accepts whatever MF_MT_FRAME_SIZE it is given and never corrects it, so leaving a
            // placeholder here mis-describes every frame that follows — the stream was 2560x1440
            // while this code assumed 1920x1080, and the picture was sheared as a result.
            return remoe::create_video_decoder(codec, window.device(),
                [&](ID3D11Texture2D* texture, std::uint32_t width,
                    std::uint32_t height, std::uint64_t timestamp_us) {
                    // A minimized/occluded window is not a stalled decoder.
                    frame_decoded();
                    if (window.present(texture, width, height)) {
                        window.update_frame_age(frame_age.relative_age_ms(timestamp_us));
                        if (!first_frame_presented) {
                            first_frame_presented = true;
                            window.notify_first_frame();
                            diagnostic_log().write("First video frame accepted by DXGI: timestamp_us=" +
                                                   std::to_string(timestamp_us));
                        }
                    }
                }, [](std::string message) {
                    diagnostic_log().write(message);
                }, stream_width, stream_height);
        };
        auto decoder = create_decoder();
        std::cout << "Decoder: " << decoder->implementation_name() << '\n';

        EncodedFrame frame;
        remoe::Av1SequenceTracker sequence;
        while (queue.pop(frame, *window.running_flag())) {
            if (weak_network && codec == remoe::VideoCodec::Av1 && frame.key_frame &&
                sequence.changed(frame.payload)) {
                frame.reset_decoder = true;
                diagnostic_log().write("AV1 sequence changed; rebuilding decoder before key frame");
            }
            if (frame.reset_decoder) {
                diagnostic_log().write("Resetting the decoder at recovered key frame #" +
                                       std::to_string(frame.frame_number));
                decoder.reset();
                decoder = create_decoder();
                std::cerr << "Decoder reset after dropping stale frames\n";
            }
            const bool detailed = frame.key_frame || frame.payload.size() >= 256 * 1024 ||
                                  frame.frame_number < 3 || frame.frame_number % 120 == 0;
            if (detailed) {
                diagnostic_log().write("Decoder submit begin: frame=" +
                    std::to_string(frame.frame_number) + ", bytes=" +
                    std::to_string(frame.payload.size()) + ", key=" +
                    (frame.key_frame ? "true" : "false") + ", timestamp_us=" +
                    std::to_string(frame.timestamp_us));
            }
            decoder->submit(frame.payload, frame.timestamp_us);
            if (detailed) {
                diagnostic_log().write("Decoder submit returned: frame=" +
                                       std::to_string(frame.frame_number));
            }
        }
        if (window.running()) decoder->drain();
    } catch (...) {
        const std::exception_ptr failure = std::current_exception();
        try {
            std::rethrow_exception(failure);
        } catch (const std::exception& error) {
            diagnostic_log().write(std::string("Decoder pipeline failed: ") + error.what());
        } catch (...) {
            diagnostic_log().write("Decoder pipeline failed with an unknown exception");
        }
        pipeline.fail(failure, queue, window);
    }
}

int run_session(const remoe::ClientOptions& options, std::unique_ptr<remoe::VideoWindow>& playback) {
    const bool resuming = playback != nullptr;
    const bool direct = !options.direct_host.empty();
    const bool weak_network = options.video_mode == remoe::ClientVideoMode::WeakNetwork;
    diagnostic_log().write(std::string("Starting client session: requested_video_mode=") +
        (weak_network ? "weak-network" : "low-latency") +
        ", fps=" + std::to_string(options.fps) +
        ", scale_percent=" + std::to_string(options.scale_percent) +
        ", rate_control=" + (options.fixed_quality ? "fixed_quality" : "cbr") +
        ", quality=" + std::to_string(options.quality) +
        ", bitrate_mbps=" + std::to_string(options.bitrate_mbps));
    auto request = remoe::make_client_config(options);
    // Preserve the local protocol's original flags; the author's clipboard-file
    // bit overlaps a different local capability and is negotiated separately.
    request.flags |= remoe::protocol::kClientCodecSelection;

    struct ClientSessionState {
        ClientWire wire;
        std::mutex mutex;
        std::condition_variable changed;
        std::optional<remoe::protocol::StreamHeader> stream_header;
        std::string error;
        bool closed = false;
        bool received_video_data_frame = false;
        bool received_rtp_frame = false;
        remoe::ClientHostRate host_rate;
        remoe::VideoWindow* window = nullptr;
        EncodedFrameQueue* queue = nullptr;
        remoe::ClientInputSender* input = nullptr;
        std::uint64_t next_frame_number = 0;
        std::chrono::steady_clock::time_point statistics_epoch =
            std::chrono::steady_clock::now();
        std::uint64_t video_bytes = 0;
        std::uint64_t network_bytes = 0;
        std::mutex clipboard_receive_mutex;
        remoe::FileClipboardLog file_clipboard_log = [](std::string_view line) { diagnostic_log().write(line); };
        remoe::FileClipboardTransfer file_clipboard_receive{file_clipboard_log};
        remoe::download::Client download;
        DWORD file_receive_sequence = 0;
        std::atomic<DWORD> clipboard_sequence{GetClipboardSequenceNumber()};
        std::atomic_uint32_t outbound_clipboard_sequence{0};
        FrameAgeTracker frame_age;
        std::atomic_uint32_t clock_sequence{0};
        remoe::VideoChunkAssembler video_assembler;
        remoe::LowLatencyVideoGate video_gate;
        std::optional<std::uint64_t> last_accepted_datagram_frame;
        bool video_gate_waiting = false;
        remoe::VideoRecoveryWatchdog video_recovery;
    };
    const auto state = std::make_shared<ClientSessionState>();

    const auto fail = [state](std::string error) {
        std::lock_guard lock(state->mutex);
        if (state->closed) return; // Late sends on a lost transport must not close the retained HWND.
        diagnostic_log().write("Session failure: " + error);
        if (state->error.empty()) state->error = std::move(error);
        if (state->window) state->window->request_close();
        if (state->queue) state->queue->stop();
        state->changed.notify_all();
    };

    const auto request_key_frame = [state, fail](bool packet_hint) {
        using Reason = remoe::VideoRecoveryWatchdog::Reason;
        Reason reason = Reason::None;
        std::int64_t packet_silence = 0;
        std::int64_t frame_silence = 0;
        bool sent = false;
        {
            std::lock_guard lock(state->mutex);
            if (!state->input || !state->queue || !state->window || !state->window->running() ||
                state->closed || !state->error.empty()) return;
            const auto now = remoe::VideoRecoveryWatchdog::Clock::now();
            const bool waiting = state->video_gate_waiting || state->queue->waiting_for_key_frame();
            reason = packet_hint ? (waiting ? Reason::WaitingForKey : Reason::None)
                                 : state->video_recovery.timer_reason(waiting, now);
            if (!state->video_recovery.reserve_request(reason, now)) return;
            if (reason == Reason::NoDecodedFrame) state->queue->recover_at_next_key_frame();
            packet_silence = state->video_recovery.packet_silence_ms(now);
            frame_silence = state->video_recovery.frame_silence_ms(now);
            // A receive callback can be under DTLS read. Post instead of re-entering SCTP.
            remoe::protocol::InputEvent event;
            event.type = remoe::protocol::InputType::RequestKeyFrame;
            sent = state->input->post(event);
        }
        if (!sent) fail("failed to queue a video key frame request");
        const char* cause = "unknown";
        switch (reason) {
        case Reason::None: break;
        case Reason::WaitingForKey: cause = "waiting-for-key"; break;
        case Reason::NoCompleteFrame: cause = "no-complete-frame"; break;
        case Reason::NoDecodedFrame: cause = "no-decoder-output"; break;
        case Reason::QuietProbe: cause = "quiet-probe"; break;
        }
        diagnostic_log().write(std::string("Video recovery key frame: ") + (sent ? "queued" : "queue failed") +
            ", cause=" + cause + ", trigger=" + (packet_hint ? "packet" : "timer") +
            ", packet_silence_ms=" + std::to_string(packet_silence) +
            ", queued_frame_silence_ms=" + std::to_string(frame_silence));
    };

    remoe::WebRtcTransport::Callbacks control_callbacks;
    control_callbacks.on_remote_answer = [state, weak_network, request_files = options.files](std::string_view sdp) {
        if (!state->wire.lock_answer("answer", sdp, request_files, weak_network))
            throw std::runtime_error("Unexpected second control answer");
    };
#if REMOE_ENABLE_SYSTEM_AUDIO
    if (options.receive_audio) {
        try {
            auto audio = std::make_shared<remoe::AudioPlayback>([](const char* reason) {
                diagnostic_log().write(std::string("Audio playback: ") + reason);
            });
            control_callbacks.receive_audio_bitrate_bps = options.audio_bitrate_kbps * 1000u;
            control_callbacks.on_audio_frame = [audio](std::vector<std::uint8_t> packet, std::uint32_t timestamp) {
                audio->enqueue(std::move(packet), timestamp);
            };
        } catch (...) {
            diagnostic_log().write("Playback unavailable. Continuing without remote audio.");
        }
    }
#endif
    control_callbacks.on_state_changed = [](remoe::WebRtcTransport::State value) {
        diagnostic_log().write(std::string("PeerConnection state: ") + state_name(value));
    };
    control_callbacks.on_ice_state_changed = [](remoe::WebRtcTransport::IceState value) {
        diagnostic_log().write(std::string("ICE state: ") + ice_state_name(value));
    };
    control_callbacks.on_local_candidate = [](auto candidate) {
        if (candidate.candidate.find(" typ srflx ") != std::string::npos) {
            std::cout << "WebRTC STUN reflexive candidate gathered\n";
        }
    };
    control_callbacks.on_open = [] {
        diagnostic_log().write("Control DataChannel opened");
        std::cout << "WebRTC control DataChannel connected\n";
    };
    control_callbacks.on_video_open = [] {
        diagnostic_log().write("Standard video track opened");
        std::cout << "WebRTC standard video track connected\n";
    };
    control_callbacks.on_video_data_open = [] {
        diagnostic_log().write("Low-latency video DataChannel opened");
        std::cout << "WebRTC low-latency video DataChannel connected\n";
    };
    control_callbacks.on_binary = [state, fail, weak_network, ceiling_bps = request.bitrate_bps](
                                      std::vector<std::uint8_t> message) {
        const auto client_receive_us = FrameAgeTracker::now_us();
        std::uint32_t magic = 0;
        if (message.size() >= sizeof(magic)) std::memcpy(&magic, message.data(), sizeof(magic));
        const auto translated = state->wire.receive(message);
        if (magic == remoe::protocol::kStreamStatusMagic) {
            // Both the author's 20-byte status and local 24-byte status share the same prefix.
            constexpr auto base_size = offsetof(remoe::protocol::StreamStatus, encode_time_us);
            remoe::protocol::StreamStatus status;
            if (!weak_network || !usable(translated) ||
                (message.size() != base_size && message.size() != sizeof(status))) return;
            std::memcpy(&status, message.data(), message.size());
            if (status.header_size != message.size()) return;
            status.header_size = sizeof(status);
            std::lock_guard lock(state->mutex);
            if (state->host_rate.observe(status, ceiling_bps) && state->window) {
                state->window->update_weak_network_status(state->received_rtp_frame,
                    state->host_rate.last_target_bps, state->host_rate.target_changed);
            }
            return;
        }
        if (!usable(translated)) {
            fail("Host sent an incompatible control message");
            return;
        }
        if (magic == remoe::kFileClipboardMagic) {
            if (!(state->wire.negotiated().client_flags & remoe::paired_wire::kClientFile) ||
                message.size() < sizeof(remoe::FileClipboardHeader)) return;
            remoe::FileClipboardHeader header;
            std::memcpy(&header, message.data(), sizeof(header));
            if (header.kind >= remoe::download::Request) {
                state->download.receive(header, std::span<const std::uint8_t>(message).subspan(sizeof(header)));
                return;
            }
            std::lock_guard lock(state->clipboard_receive_mutex);
            if (header.kind == 1) state->file_receive_sequence = GetClipboardSequenceNumber();
            if (auto path = state->file_clipboard_receive.receive(message)) {
                remoe::PendingClipboardFile cache{*path};
                if (state->file_receive_sequence != GetClipboardSequenceNumber()) {
                    remoe::log_file_clipboard(state->file_clipboard_log, "publish_skipped_sequence_changed", header);
                } else if (remoe::write_clipboard_file(*path, state->file_clipboard_log, header)) {
                    cache.published = true;
                    state->clipboard_sequence = GetClipboardSequenceNumber();
                }
            }
            return;
        }
        if (message.size() == sizeof(remoe::protocol::ClockSyncResponse)) {
            remoe::protocol::ClockSyncResponse response;
            std::memcpy(&response, message.data(), sizeof(response));
            if (response.magic == remoe::protocol::kClockSyncMagic) {
                if (response.version != remoe::protocol::kVersion ||
                    response.header_size != sizeof(response) || response.reserved != 0) {
                    fail("host sent an invalid clock synchronization response");
                    return;
                }
                state->frame_age.observe_sync(response, client_receive_us);
                return;
            }
        }
        if (message.size() >= sizeof(remoe::protocol::ClipboardHeader)) {
            remoe::protocol::ClipboardHeader clipboard;
            std::memcpy(&clipboard, message.data(), sizeof(clipboard));
            if (clipboard.magic == remoe::protocol::kClipboardMagic) {
                if (!remoe::validate_clipboard_message(message)) {
                    fail("host sent an invalid clipboard message");
                    return;
                }
                std::lock_guard lock(state->clipboard_receive_mutex);
                state->file_clipboard_receive.cancel_receive();
                if (remoe::write_clipboard_text(remoe::clipboard_message_text(message))) {
                    state->clipboard_sequence = GetClipboardSequenceNumber();
                } else {
                    std::cerr << "Could not update the Windows clipboard\n";
                }
                return;
            }
        }
        // Codec support report (CDSP): the host's answer to our ReportVideoCodecs — what it can
        // encode and what this session settled on. Recorded here; the picker UI comes later.
        if (message.size() >= sizeof(remoe::protocol::CodecSupportHeader)) {
            remoe::protocol::CodecSupportHeader support{};
            std::memcpy(&support, message.data(), sizeof(support));
            if (support.magic == remoe::protocol::kCodecSupportMagic) {
                std::string summary = "Host offered codecs:";
                const std::size_t wanted = sizeof(support) +
                    static_cast<std::size_t>(support.count) * sizeof(remoe::protocol::CodecSupportEntry);
                if (message.size() >= wanted) {
                    for (std::uint32_t index = 0; index < support.count; ++index) {
                        remoe::protocol::CodecSupportEntry entry{};
                        std::memcpy(&entry,
                                    message.data() + sizeof(support) +
                                        index * sizeof(entry),
                                    sizeof(entry));
                        summary += " " + std::to_string(entry.codec) + "(" +
                                   ((entry.flags & remoe::protocol::kCodecSupported) ? "y" : "n") +
                                   ((entry.flags & remoe::protocol::kCodecHardware) ? "/hw" : "/sw") + ")";
                    }
                }
                summary += ", current=" + std::to_string(support.current);
                diagnostic_log().write(summary);
                return;
            }
        }
        if (message.size() != sizeof(remoe::protocol::StreamHeader)) {
            fail("host sent an unexpected WebRTC control message");
            return;
        }
        remoe::protocol::StreamHeader header;
        std::memcpy(&header, message.data(), sizeof(header));
        diagnostic_log().write("Stream header received: codec=" +
            std::to_string(header.codec) + ", size=" + std::to_string(header.width) + "x" +
            std::to_string(header.height) + ", fps=" + std::to_string(header.fps_num) +
            ", bitrate_bps=" + std::to_string(header.bitrate_bps) + ", quality=" +
            std::to_string(header.quality));
        {
            std::lock_guard lock(state->mutex);
            if (state->stream_header) {
                if (state->error.empty()) state->error = "host sent multiple stream headers";
            } else {
                state->stream_header = header;
            }
        }
        state->changed.notify_all();
    };
    control_callbacks.on_video_binary = [state, fail, request_key_frame](
                                            std::vector<std::uint8_t> message) {
        try {
            bool request_recovery = false;
            std::unique_lock lock(state->mutex);
            if (!state->queue || !state->window || !state->input) return;
            state->network_bytes += message.size();
            auto assembled = state->video_assembler.consume(
                std::span<const std::uint8_t>(message));
            // The assembler has validated this header. A duplicate or late chunk
            // still counts as traffic, but cannot begin a new wait for video.
            remoe::protocol::VideoChunkHeader chunk;
            std::memcpy(&chunk, message.data(), sizeof(chunk));
            const auto now = std::chrono::steady_clock::now();
            state->video_recovery.packet_received(now, !state->last_accepted_datagram_frame ||
                                                      chunk.frame_number > *state->last_accepted_datagram_frame);
            auto decision = state->video_gate.evaluate(
                std::move(assembled.frame), assembled.loss_detected);
            request_recovery = decision.request_key_frame;
            if (request_recovery) {
                state->video_gate_waiting = true;
                state->video_assembler.clear();
            }

            if (decision.frame) {
                state->received_video_data_frame = true;
                state->last_accepted_datagram_frame = decision.frame->frame_number;
                if (decision.frame->key_frame) state->video_gate_waiting = false;
                EncodedFrame frame;
                frame.frame_number = decision.frame->frame_number;
                frame.timestamp_us = decision.frame->timestamp_us;
                frame.key_frame = decision.frame->key_frame;
                frame.reset_decoder = decision.reset_decoder;
                frame.payload = std::move(decision.frame->payload);
                if (frame.key_frame || frame.payload.size() >= 256 * 1024) {
                    diagnostic_log().write("Low-latency video frame received: frame=" +
                        std::to_string(frame.frame_number) + ", bytes=" +
                        std::to_string(frame.payload.size()) + ", key=" +
                        (frame.key_frame ? "true" : "false") + ", timestamp_us=" +
                        std::to_string(frame.timestamp_us));
                }
                state->video_bytes += frame.payload.size();
                const auto queued = state->queue->push(std::move(frame));
                if (queued == EncodedFrameQueue::PushResult::Queued) state->video_recovery.frame_queued(now);
                request_recovery |= queued == EncodedFrameQueue::PushResult::RequestKeyFrame;
            }

            const double elapsed =
                std::chrono::duration<double>(now - state->statistics_epoch).count();
            if (elapsed >= 1.0) {
                state->window->update_transfer_statistics(
                    static_cast<double>(state->video_bytes) * 8.0 / elapsed / 1'000'000.0,
                    static_cast<double>(state->network_bytes) / elapsed / 1'000'000.0);
                state->statistics_epoch = now;
                state->video_bytes = 0;
                state->network_bytes = 0;
            }
            lock.unlock();
            if (request_recovery) request_key_frame(true);
        } catch (const std::exception& error) {
            fail(error.what());
        }
    };
    control_callbacks.on_video_frame = [state, fail, request_key_frame, weak_network](
                                           std::vector<std::uint8_t> payload,
                                           std::uint64_t timestamp_us,
                                           bool key_frame) {
        try {
            if (payload.empty()) return;
            std::unique_lock lock(state->mutex);
            if (!state->received_rtp_frame) {
                state->received_rtp_frame = true;
                diagnostic_log().write("First complete video frame received via RTP");
                if (weak_network && state->window) {
                    state->window->update_weak_network_status(true, state->host_rate.last_target_bps,
                                                              state->host_rate.target_changed);
                }
            }
            if (!state->queue || !state->window || !state->input) return;
            state->video_recovery.packet_received();
            EncodedFrame frame;
            frame.frame_number = state->next_frame_number++;
            frame.timestamp_us = timestamp_us;
            frame.key_frame = key_frame;
            frame.payload = std::move(payload);
            if (key_frame || frame.payload.size() >= 256 * 1024) {
                diagnostic_log().write("Encoded video frame received: frame=" +
                    std::to_string(frame.frame_number) + ", bytes=" +
                    std::to_string(frame.payload.size()) + ", key=" +
                    (key_frame ? "true" : "false") + ", timestamp_us=" +
                    std::to_string(timestamp_us));
            }
            state->video_bytes += frame.payload.size();
            state->network_bytes += frame.payload.size();
            const auto now = std::chrono::steady_clock::now();
            const double elapsed =
                std::chrono::duration<double>(now - state->statistics_epoch).count();
            if (elapsed >= 1.0) {
                state->window->update_transfer_statistics(
                    static_cast<double>(state->video_bytes) * 8.0 / elapsed / 1'000'000.0,
                    static_cast<double>(state->network_bytes) / elapsed / 1'000'000.0);
                state->statistics_epoch = now;
                state->video_bytes = 0;
                state->network_bytes = 0;
            }
            const auto queued = state->queue->push(std::move(frame));
            if (queued == EncodedFrameQueue::PushResult::Queued) state->video_recovery.frame_queued();
            lock.unlock();
            if (queued == EncodedFrameQueue::PushResult::RequestKeyFrame) request_key_frame(true);
        } catch (const std::exception& error) {
            fail(error.what());
        }
    };
    control_callbacks.on_closed = [state, direct, resuming] {
        state->download.disconnect();
        diagnostic_log().write("WebRTC transport closed");
        std::lock_guard lock(state->mutex);
        state->closed = true;
        if (state->window && state->window->running()) {
            // A minimized or occluded window can receive video without presenting it.
            const bool streaming = state->received_video_data_frame || state->received_rtp_frame;
            if (direct && state->error.empty() && (streaming || resuming))
                state->window->request_reconnect();
            else
                state->window->request_close();
        }
        if (state->queue) state->queue->stop();
        state->changed.notify_all();
    };
    control_callbacks.on_error = [fail](std::string error) {
        diagnostic_log().write("WebRTC error: " + error);
        std::cerr << "WebRTC error: " << error << '\n';
        fail(std::move(error));
    };
    control_callbacks.on_diagnostic = [](std::string message) {
        diagnostic_log().write("Transport: " + message);
    };

    if (direct) {
        // Do not copy a peer or TLS library error into diagnostics or UI.
        control_callbacks.on_error = [fail](std::string) { fail("Authenticated direct transport failed"); };
        control_callbacks.on_diagnostic = [](std::string) {};
        diagnostic_log().write("Starting authenticated direct connection");
    } else {
        std::cout << "Connecting through WebRTC invite URL...\n";
    }
    // ★ The OFFER decides the codec — not the in-band report. SDP is negotiated before
    // ReportVideoCodecs arrives, so by the time the host reads the report its transport has
    // already built a track. A forced choice therefore has to restrict the OFFER, which is
    // exactly what Android's setCodecPreferences does. Without this the host answered AV1 (its
    // own favourite among everything offered), the transport built an AV1 track, and reporting
    // H265 only produced a MISMATCH line in the host log while H265 was never encoded.
    // (An empty list is also not neutral: it means "no video m-line at all", so never pass one.)
    using VideoCodec = remoe::WebRtcTransport::VideoCodec;

    // ★★★ Probe FIRST, before the offer is built — this is the fix for a real failure measured
    // on 2026-09-29.
    //
    // "Automatic" used to put all three codecs in the offer and then compute the mask from that
    // same list, so the mask was never 0 and the probe result was only ever consulted as a
    // fallback that never triggered. On an Intel-only machine (decodes H264, nothing else) the
    // host therefore received "AV1|H265|H264", picked its own favourite AV1, and the session
    // died on the first frame with "no AV1 decoder is available". Advertising everything the
    // code supports is not "automatic" — the OFFER is what decides the codec (rule 72), so it
    // must name only what this machine can actually decode.
    //
    // ★ Probe ONCE per process, and only for "automatic":
    //  1. The host makes the same kind of choice for its own encoder probe.
    //  2. Probing per session leaks: it builds real decoder sessions for three codecs, and a
    //     constructor that throws never runs its destructor, so a failing backend's runtime
    //     stays loaded. That is the shape of "first connection fine, second one broken".
    // An explicit choice skips the probe entirely — the offer already carries that decision.
    const bool automatic = options.codec.empty() || options.codec == "auto";
    std::uint32_t probed_mask = 0;
    if (automatic) {
        static const std::uint32_t cached_probe_mask = [] {
            std::uint32_t mask = 0;
            Microsoft::WRL::ComPtr<ID3D11Device> probe_device;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> probe_context;
            D3D_FEATURE_LEVEL probe_level{};
            if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr,
                                            0, D3D11_SDK_VERSION, &probe_device, &probe_level,
                                            &probe_context))) {
                for (const auto& support : remoe::probe_video_decoders(probe_device.Get())) {
                    if (!support.available()) continue;
                    mask |= remoe::protocol::codec_bit(remoe::codec_wire_value(support.codec));
                }
            }
            return mask;
        }();
        probed_mask = cached_probe_mask;
    }

    std::vector<VideoCodec> decodable_video_codecs;
    const std::string& forced_codec = options.codec;
    if (forced_codec.empty() || forced_codec == "auto") {
        // ★ Only what the probe reported as decodable, in preference order (AV1 > H265 > H264).
        // Deliberately no "all three" fallback here: if the probe found nothing, offering codecs
        // this machine cannot decode only moves the failure later (first frame instead of first
        // connect). The hard guard below still keeps the list non-empty, because an empty list
        // means "no video m-line at all".
        for (const auto codec : {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264}) {
            if ((probed_mask & remoe::protocol::codec_bit(remoe::codec_wire_value(codec))) != 0) {
                decodable_video_codecs.push_back(codec);
            }
        }
    } else if (forced_codec == "av1") {
        decodable_video_codecs = {VideoCodec::Av1};
    } else if (forced_codec == "h265" || forced_codec == "hevc") {
        decodable_video_codecs = {VideoCodec::H265};
    } else if (forced_codec == "h264" || forced_codec == "avc") {
        decodable_video_codecs = {VideoCodec::H264};
    } else {
        throw std::runtime_error("unknown codec choice: " + forced_codec +
                                 " (use auto, av1, h265 or h264)");
    }
    // ★★ HARD GUARD: this list must never be empty.
    //
    // An empty list means "no video m-line at all" to the transport — it declares nothing, the
    // host opens no track, and the session dies with "closed before the stream header". The SAME
    // emptiness also makes the codec mask below evaluate to 0, which the host reports as
    // "client offers (none)" and closes the session for. One emptiness, two symptoms, and
    // neither of them points at the option parsing that produced it.
    if (decodable_video_codecs.empty()) {
        decodable_video_codecs = {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264};
    }
    // ★★ Compute the codec mask HERE, before the list is handed to the transport.
    //
    // `establish_webrtc_over_websocket` takes the list by value, so the call below does
    // `std::move(decodable_video_codecs)` — and every use of the vector afterwards therefore
    // sees an EMPTY one. The mask was being recomputed further down, so it always summed
    // nothing, fell back to AV1, and the host logged
    // "negotiation disagrees with the transport: on the wire H265, negotiation said AV1".
    // That is also why "automatic" worked (its mask comes from the probe, not from this loop)
    // while any explicit choice looked broken.
    std::uint32_t decodable_mask = 0;
    for (const auto codec : decodable_video_codecs) {
        decodable_mask |= remoe::protocol::codec_bit(remoe::codec_wire_value(codec));
    }
    const auto connect = [&](std::chrono::milliseconds timeout) {
        return remoe::connect_client_transport(options, std::move(control_callbacks), timeout,
                                               std::move(decodable_video_codecs));
    };
    std::unique_ptr<remoe::WebRtcTransport> control_channel;
    if (resuming) {
        using namespace std::chrono_literals;
        auto connection = std::async(std::launch::async, [&] { return connect(5s); });
        while (connection.wait_for(0ms) != std::future_status::ready) {
            if (!playback->wait_for_reconnect(30)) return 0;
        }
        if (!playback->wait_for_reconnect(0)) return 0;
        try {
            control_channel = connection.get();
        } catch (const std::runtime_error&) {
            diagnostic_log().write("Direct reconnect: transport unavailable");
            return 0;
        }
    } else {
        try {
            control_channel = connect(std::chrono::seconds(15));
        } catch (...) {
            if (!direct) throw;
            throw std::runtime_error("Authenticated direct connection setup failed");
        }
    }
    if (!state->wire.send_config(request)) {
        if (resuming) return 0;
        throw std::runtime_error("Invalid control negotiation");
    }
    const bool files_enabled = (request.flags & remoe::paired_wire::kClientFile) != 0;
    if (!files_enabled && options.files)
        diagnostic_log().write("File transfer was not negotiated; keeping text clipboard only.");
#if REMOE_ENABLE_SYSTEM_AUDIO
    if (options.receive_audio) diagnostic_log().write("Negotiated playback bitrate: " +
        std::to_string(control_channel->audio_receive_bitrate_bps()));
#endif
    if (!control_channel->send_binary(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(&request), sizeof(request)))) {
        if (resuming) return 0;
        throw std::runtime_error("failed to send the WebRTC stream request");
    }

    // ★ The REPORT still goes out immediately after ClientConfig, which is the only window the
    // host waits in (a bounded 500 ms before it builds this session's encoder) — that timing is
    // unchanged. What moved is only the *probe*: it now runs before the offer is built (see
    // above), so no time is wasted here and the report cannot disagree with the offer.
    if (decodable_mask == 0) {
        // Reachable only when the probe found nothing: reporting "nothing" makes the host see an
        // empty intersection and refuse the session outright, so name AV1 and let the decoder
        // error explain itself.
        decodable_mask = remoe::protocol::kCodecBitAv1;
    }
    if (!options.codec.empty() && options.codec != "auto") {
        // A forced choice is a SINGLE bit, which the host reads as "I insist on exactly this one".
        // ★★ It is already computed above, from the list that built the offer. Recomputing it
        // HERE was the bug: by now `decodable_video_codecs` has been moved into the transport and
        // is empty, so the mask silently collapsed to 0 and then to the AV1 fallback — which is
        // why an explicit H265 choice reported AV1 while the offer correctly said H265.
        // Nothing to do here any more; kept as a comment so the trap is not re-introduced.
    }
    // ★★ And the mask must never go out as 0 either — the host reads an empty intersection as
    // "no shared codec" and closes the session ("client offers (none)"). Derived from the same
    // list as the offer, so the two can no longer disagree.
    if (decodable_mask == 0) {
        for (const auto codec : decodable_video_codecs) {
            decodable_mask |= remoe::protocol::codec_bit(remoe::codec_wire_value(codec));
        }
        if (decodable_mask == 0) decodable_mask = remoe::protocol::kCodecBitAv1;
    }
    diagnostic_log().write("Reported decodable codecs: mask=" + std::to_string(decodable_mask) +
                           " (" + std::string(remoe::protocol::codec_mask_summary(decodable_mask)) +
                           "), forced=" + (options.codec.empty() ? "no" : options.codec));
    {
        remoe::protocol::InputEvent report;
        report.type = remoe::protocol::InputType::ReportVideoCodecs;
        report.value1 = static_cast<std::int32_t>(decodable_mask);
        if (!send_packet(*control_channel, state->wire, report)) {
            if (resuming) return 0;
            throw std::runtime_error("failed to report the decodable video codecs");
        }
    }

    remoe::protocol::StreamHeader stream_header;
    {
        std::unique_lock lock(state->mutex);
        const auto header_or_closed = [&] {
            return state->stream_header.has_value() || state->closed || !state->error.empty();
        };
        if (resuming) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!header_or_closed()) {
                lock.unlock();
                if (!playback->wait_for_reconnect(30)) return 0;
                lock.lock();
                if (std::chrono::steady_clock::now() >= deadline) {
                    diagnostic_log().write("Direct reconnect: stream header timed out");
                    return 0;
                }
            }
            if (state->closed && state->error.empty()) return 0;
        } else if (!state->changed.wait_for(lock, std::chrono::seconds(weak_network ? 20 : 15), header_or_closed)) {
            throw std::runtime_error(weak_network
                ? "Weak network: no stream header. Host RTP/CBR unavailable; reconnect in low-latency mode."
                : "host never announced a video stream within 15s");
        }
        if (!state->error.empty()) throw std::runtime_error(state->error);
        if (!state->stream_header) {
            throw std::runtime_error(weak_network
                ? "Weak network: no stream header. Host RTP/CBR unavailable; reconnect in low-latency mode."
                : "WebRTC connection closed before the stream header");
        }
        stream_header = *state->stream_header;
    }
    validate_stream_header(stream_header);
    // ★ The stream header is the authority on what to decode, and it carries the codec the
    // negotiation actually settled on. validate_stream_header() accepts every codec this build
    // knows (AV1 / H265 / H264); it used to hard-code AV1 and reject the other two, which is
    // exactly why an explicit H265 choice ended in "connection closed" with nothing to read.
    // ★ Stale comments cost a whole detour on 2026-09-29: this block still claimed
    // "deliberately still AV1-only in P1" long after the check had been generalised. When the
    // code moves ahead, the comment has to move with it — otherwise it reads as a live fact.
    const auto decoder_codec = remoe::video_codec_from_wire(stream_header.codec);
    if (!decoder_codec) {
        throw std::runtime_error("host announced a codec this build does not know");
    }
    if (stream_header.fps_num != request.fps_num ||
        stream_header.fps_den != request.fps_den ||
        stream_header.bitrate_bps != request.bitrate_bps ||
        stream_header.rate_control != request.rate_control ||
        stream_header.quality != request.quality) {
        throw std::runtime_error(weak_network
            ? "Host did not honor the requested RTP/CBR settings; reconnect in low-latency mode."
            : "host did not honor the requested video parameters");
    }
    std::cout << "Stream: " << stream_header.width << 'x' << stream_header.height << ", "
              << stream_header.fps_num << '/' << stream_header.fps_den << " fps, ";
    if (stream_header.rate_control == remoe::protocol::VideoRateControl::FixedQuality) {
        std::cout << "fixed quality " << stream_header.quality << ", network target "
                  << stream_header.bitrate_bps / 1'000'000.0 << " Mbps\n";
    } else {
        std::cout << stream_header.bitrate_bps / 1'000'000.0
                  << (weak_network ? " Mbps CBR ceiling\n" : " Mbps CBR\n");
    }

    for (int sample = 0; sample < 8; ++sample) {
        if (!send_clock_sync(*control_channel, state->wire, state->clock_sequence++)) {
            if (resuming) return 0;
            throw std::runtime_error("failed to synchronize clocks with the host");
        }
    }

    remoe::ClientInputSender input([&control_channel, state, fail](const auto& event) {
        if (send_packet(*control_channel, state->wire, event)) return true;
        fail("failed to send a control event");
        return false;
    });
    if (!playback) {
        playback = std::make_unique<remoe::VideoWindow>(stream_header.width, stream_header.height, weak_network);
    }
    auto& window = *playback;
    switch (*decoder_codec) {
    case remoe::VideoCodec::Av1: window.set_codec_name(L"AV1"); break;
    case remoe::VideoCodec::H265: window.set_codec_name(L"H265"); break;
    case remoe::VideoCodec::H264: window.set_codec_name(L"H264"); break;
    }
    constexpr std::size_t minimum_queue_bytes = 8 * 1024 * 1024;
    constexpr std::size_t maximum_queue_bytes = 64 * 1024 * 1024;
    const std::size_t two_seconds_of_stream =
        static_cast<std::size_t>(stream_header.bitrate_bps) / 8 * 2;
    const std::size_t queue_bytes = (std::clamp)(two_seconds_of_stream,
                                                 minimum_queue_bytes,
                                                 maximum_queue_bytes);
    const std::size_t queue_frames = static_cast<std::size_t>(stream_header.fps_num) * 2;
    EncodedFrameQueue queue(queue_bytes, queue_frames);
    PipelineState pipeline;
    // These objects are per connection, even while the same window survives.
    struct PlaybackBinding {
        ClientSessionState& state;
        remoe::VideoWindow& window;
        ~PlaybackBinding() {
            {
                std::lock_guard lock(state.mutex);
                state.window = nullptr;
                state.queue = nullptr;
                state.input = nullptr;
            }
            window.detach_session();
        }
    } binding{*state, window};
    window.set_input_callback([&input](const remoe::protocol::InputEvent& event) {
        if (input.post(event)) return true;
        diagnostic_log().write("Input queue full or closed; ending session");
        return false;
    });
    if (files_enabled) {
        window.set_download_callback([state](HWND owner, bool clicked) {
            return state->download.update(clicked, [owner](const std::wstring& name, std::uint64_t size) {
                wchar_t path[4096]{}, title[128]{};
                wcscpy_s(path, name.c_str());
                swprintf_s(title, L"保存到本机 · %.2f MiB · 请选择新文件名", size / 1048576.);
                OPENFILENAMEW dialog{sizeof(dialog)};
                dialog.hwndOwner = owner;
                dialog.lpstrTitle = title;
                dialog.lpstrFilter = L"所有文件\0*.*\0";
                dialog.lpstrFile = path;
                dialog.nMaxFile = static_cast<DWORD>(std::size(path));
                dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT |
                               OFN_NODEREFERENCELINKS | OFN_NOTESTFILECREATE;
                while (GetSaveFileNameW(&dialog)) {
                    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return std::filesystem::path(path);
                    MessageBoxW(owner, L"同名文件已存在，请换一个文件名。", L"remoe", MB_ICONINFORMATION);
                }
                return std::filesystem::path{};
            });
        });
    } else {
        window.set_download_callback({});
    }
    {
        std::lock_guard lock(state->mutex);
        if (!state->error.empty()) throw std::runtime_error(state->error);
        if (state->closed) {
            if (resuming) return 0;
            throw std::runtime_error("WebRTC closed before playback started");
        }
        state->window = &window;
        state->queue = &queue;
        state->input = &input;
        if (weak_network) {
            window.update_weak_network_status(state->received_rtp_frame,
                state->host_rate.last_target_bps, state->host_rate.target_changed);
        }
        state->statistics_epoch = std::chrono::steady_clock::now();
        state->video_recovery = remoe::VideoRecoveryWatchdog(state->statistics_epoch);
    }
    remoe::protocol::StreamReady ready;
    if (!send_packet(*control_channel, state->wire, ready)) {
        if (resuming) return 0;
        throw std::runtime_error("failed to acknowledge the WebRTC video stream");
    }
    if (resuming && !window.wait_for_reconnect(0)) return 0;
    {
        std::lock_guard lock(state->mutex);
        if (!state->error.empty()) throw std::runtime_error(state->error);
        if (state->closed) return 0;
        if (resuming) window.resume_playback();
    }
    std::thread decoder(decode_frames, std::ref(window), std::ref(queue),
                        std::ref(pipeline), std::ref(state->frame_age), *decoder_codec,
                        stream_header.width, stream_header.height, weak_network, std::function<void()>([state] {
                            std::lock_guard lock(state->mutex);
                            state->video_recovery.frame_decoded();
                        }));
    std::atomic_bool clock_running{true};
    std::thread clock_monitor([&] {
        int ticks = 0;
        while (clock_running && control_channel->is_open()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!clock_running) break;
            request_key_frame(false);
            if (++ticks >= 100) {
                ticks = 0;
                if (!send_clock_sync(*control_channel, state->wire, state->clock_sequence++)) {
                    diagnostic_log().write("Periodic clock sync send failed");
                }
            }
        }
    });
    std::atomic_bool clipboard_running{true};
    std::thread clipboard_monitor([&] {
        // Outbound state belongs to this worker. Never hold the receive lock while sending on SCTP.
        remoe::FileClipboardTransfer file_clipboard_send{state->file_clipboard_log};
        while (clipboard_running && control_channel->is_open()) {
            if (files_enabled) {
                if (auto command = state->download.take_command(); command &&
                    !control_channel->send_binary(remoe::make_file_clipboard_message(*command))) {
                    state->download.disconnect();
                    break;
                }
            }
            const DWORD current = GetClipboardSequenceNumber();
            const DWORD previous = state->clipboard_sequence.exchange(current);
            if (current != previous) {
                if (files_enabled) file_clipboard_send.cancel_send();
                if (files_enabled && remoe::clipboard_has_files()) {
                    if (auto path = remoe::read_clipboard_file(state->file_clipboard_log))
                        file_clipboard_send.offer(*path);
                } else if (auto text = remoe::read_clipboard_text(); text &&
                    !send_clipboard_text(*control_channel, state->wire, *text,
                                         state->outbound_clipboard_sequence++)) {
                    if (control_channel->is_open()) fail("failed to send clipboard text to the host");
                    break;
                }
            }
            if (files_enabled && !file_clipboard_send.pump_batch(
                    [&](auto bytes) { return control_channel->send_binary(bytes); },
                    [&] { return control_channel->buffered_amount(); })) {
                break;
            }
            std::this_thread::sleep_for(!files_enabled ? std::chrono::milliseconds(100) :
                (file_clipboard_send.sending() ? remoe::kClipboardFileActivePoll : remoe::kClipboardFileIdlePoll));
        }
    });
    const int result = window.message_loop();
    window.stop();
    queue.stop();
    clipboard_running = false;
    clock_running = false;
    bool drain_input;
    {
        std::lock_guard lock(state->mutex);
        state->window = nullptr;
        state->queue = nullptr;
        state->input = nullptr;
        drain_input = !state->closed && state->error.empty();
    }
    // A local close queues releases in order; a severed session must discard old input.
    input.stop(drain_input);
    control_channel->close();
    clipboard_monitor.join();
    state->download.disconnect();
    clock_monitor.join();
    decoder.join();
    {
        std::lock_guard lock(state->mutex);
        if (!state->error.empty()) throw std::runtime_error(state->error);
    }
    pipeline.rethrow_if_failed();
    return result;
}

int run(remoe::ClientOptions& options) {
    struct ClearDirectKey {
        std::string& key;
        ~ClearDirectKey() { if (!key.empty()) SecureZeroMemory(key.data(), key.size()); }
    } clear{options.direct_key};
    std::unique_ptr<remoe::VideoWindow> playback;
    int result = run_session(options, playback);
    unsigned attempts = 0;
    while (!options.direct_host.empty() && playback && playback->reconnect_requested()) {
        if (attempts == 6) {
            throw std::runtime_error("Direct connection interrupted. Could not reconnect to the Host.");
        }
        if (!playback->wait_for_reconnect(attempts == 0 ? 500 : 1000)) return 0;
        diagnostic_log().write("Direct reconnect attempt " + std::to_string(++attempts));
        const auto started = std::chrono::steady_clock::now();
        result = run_session(options, playback);
        if (std::chrono::steady_clock::now() - started >= std::chrono::seconds(30)) attempts = 0;
    }
    return result;
}

} // namespace

// `--list-decoders` — answers "which codecs can this machine actually decode, and with
// what" without needing a host. The counterpart of the host's `--check-encoder`, and the
// observable form of the probe (an unsupported capability has to be visible, not inferred
// from a black screen).
//
// A WIN32-subsystem process has no stdout, so the report goes to the diagnostic log and a
// message box; a console is attached when one exists (i.e. run from a shell).
int run_decoder_probe() {
    // ★ Each stage writes a breadcrumb before it runs. The first version of this function
    // died with a segfault and left nothing past "process started" — and a bare crash gives
    // no way to tell "no Intel adapter" (expected, and the whole point) from "the probe
    // itself is broken" (a bug in our code).
    diagnostic_log().write("Decoder probe: start");

    const auto to_utf8 = [](std::wstring_view value) {
        if (value.empty()) return std::string{};
        const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                             static_cast<int>(value.size()), nullptr, 0,
                                             nullptr, nullptr);
        std::string result(static_cast<std::size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                            result.data(), size, nullptr, nullptr);
        return result;
    };

    diagnostic_log().write("Decoder probe: creating a D3D11 device");
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT created = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                              nullptr, 0, D3D11_SDK_VERSION, &device, &level,
                                              &context);
    diagnostic_log().write("Decoder probe: D3D11CreateDevice returned " + std::to_string(created));
    std::string report = "remoe client - decoders\r\n\r\n";
    if (FAILED(created)) {
        report += "no D3D11 device could be created, HRESULT " + std::to_string(created);
    } else {
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(device.As(&dxgi_device)) && SUCCEEDED(dxgi_device->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC description{};
            if (SUCCEEDED(adapter->GetDesc(&description))) {
                report += "adapter: " + to_utf8(description.Description) + "\r\n\r\n";
            }
        }
        diagnostic_log().write("Decoder probe: probing oneVPL for each codec");
        for (const auto& entry : remoe::probe_video_decoders(device.Get())) {
            report += std::string(remoe::codec_name(entry.codec));
            report += entry.available() ? ": available - " : ": unavailable - ";
            report += entry.reason;
            report += "\r\n";
        }
        // ★★ oneVPL internals: the lines above say WHAT failed, this says WHICH implementation
        // the dispatcher matched and whether it accepts a D3D11 device. That distinction is the
        // whole question on a Gen9 machine, where the legacy Media SDK runtime (API 1.35) will
        // create a session but rejects MFX_HANDLE_D3D11_DEVICE with -16.
        report += "\r\n";
        report += remoe::describe_vpl_implementations(device.Get());
    }
    diagnostic_log().write("Decoder probe:\n" + report);
    // A WIN32-subsystem process has no stdout, and attaching to a parent console is not
    // dependable (a terminal emulator hands the process a pipe, not a console), so the
    // report also goes to a file next to the client's own log — readable with no console.
    try {
        const std::filesystem::path& log_path = diagnostic_log().path();
        if (!log_path.empty()) {
            std::ofstream report_file(log_path.parent_path() / L"decoder-probe.txt",
                                      std::ios::out | std::ios::trunc);
            if (report_file) report_file << report << std::flush;
        }
    } catch (...) {
    }
    MessageBoxA(nullptr, report.c_str(), "remoe client - decoders", MB_OK | MB_ICONINFORMATION);
    return 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    try {
        diagnostic_log().write("remoe_client process started; protocol=" +
                               std::to_string(remoe::protocol::kVersion));
        // ★ The CRT's ANSI argument globals are NOT populated for a wWinMain process — only
        // the wide __wargv is. Touching __argv[1] therefore dereferenced a null pointer, so
        // --list-decoders segfaulted before it could log a single breadcrumb and looked like a
        // switch that did nothing at all. Everything below reads __wargv and converts once,
        // which also removes the same null hazard from the parse_options() call.
        std::vector<std::string> argument_text;
        std::vector<const char*> arguments;
        for (int index = 0; index < __argc; ++index) {
            const wchar_t* wide = (__wargv != nullptr && __wargv[index] != nullptr)
                ? __wargv[index] : L"";
            const std::wstring_view value(wide);
            const int size = value.empty() ? 0
                : WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                      nullptr, 0, nullptr, nullptr);
            std::string text(static_cast<std::size_t>(size), '\0');
            if (!value.empty()) {
                WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                    text.data(), size, nullptr, nullptr);
            }
            argument_text.push_back(std::move(text));
        }
        // argv[0] must exist even if the CRT handed us nothing to convert.
        if (argument_text.empty()) argument_text.emplace_back();
        for (std::string& text : argument_text) arguments.push_back(text.data());

        // Scanned before parse_options(): this switch takes no value, and parse_options()
        // expects a value after every option it recognises.
        for (std::size_t index = 1; index < arguments.size(); ++index) {
            if (std::string_view(arguments[index]) == "--list-decoders") {
                return run_decoder_probe();
            }
        }
        auto parsed = remoe::parse_client_options(std::span<const char* const>(arguments).subspan(1));
        if (!parsed) {
            print_help();
            return 0;
        }
        if (parsed->signaling_url.empty() && parsed->direct_host.empty()) {
            remoe::show_client_launcher([](const remoe::ClientLaunchSelection& selected) {
                remoe::ClientOptions options;
                options.codec = selected.codec;
                options.signaling_url = selected.invite_url;
                options.video_mode = selected.weak_network ? remoe::ClientVideoMode::WeakNetwork
                                                           : remoe::ClientVideoMode::LowLatency;
                const remoe::VideoPreferences preferences{selected.fps, selected.bitrate_mbps,
                    selected.scale_percent, selected.fixed_quality, selected.quality, selected.audio_bitrate_kbps};
                static_cast<remoe::VideoPreferences&>(options) =
                    remoe::session_video_preferences(preferences, options.video_mode);
                options.receive_audio = selected.receive_audio;
                options.files = selected.files;
#if REMOE_ENABLE_PAIRED_DIRECT
                if (selected.direct_target) {
                    options.direct_host = selected.direct_target->address;
                    options.direct_port = selected.direct_target->port;
                    options.direct_key = selected.direct_target->key();
                }
#endif
                run(options);
            }, parsed->codec);
            return 0;
        }
        return run(*parsed);
    } catch (const std::exception& error) {
        diagnostic_log().write(std::string("Fatal client error: ") + error.what());
        MessageBoxA(nullptr, error.what(), "remoe client error", MB_OK | MB_ICONERROR);
        return 1;
    }
}
