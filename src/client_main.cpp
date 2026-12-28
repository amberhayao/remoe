#include "client_options.h"
#include "client_input_sender.h"
#include "adaptive_resolution.h"
#include "clipboard.h"
#include "file_clipboard.h"
#include "file_download.h"
#include "frame_age.h"
#include "launcher_window.h"
#include "protocol.h"
#include "stream_status.h"
#include "video_chunk_assembler.h"
#include "video_decoder.h"
#include "windows_audio.h"
#include "video_recovery_watchdog.h"
#include "video_window.h"

#include <Windows.h>
#include <commdlg.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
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
        "remoe_client - low-power Intel AV1 remote desktop viewer\n\n"
        "Usage: remoe_client [options]\n"
        "  --fps <1-240>     Requested frame rate (default: 60)\n"
        "  --bitrate <Mbps>  Requested bitrate (default: 20); ceiling in weak-network mode\n"
        "  --video-mode <low-latency|weak-network>  Default: low-latency DataChannel\n"
        "    weak-network uses RTP and CBR; rate changes depend on Host/encoder support.\n"
        "  --video-codec <auto|av1|h265|h264|legacy> Codec preference in weak-network mode.\n"
        "    If unsupported, reconnect with --video-mode low-latency.\n"
        "  --audio-bitrate <kbps>  Requested Opus bitrate, 6..510 (default: 96)\n"
        "  --quality <1-51>  Fixed quality (low-latency only); smaller is higher quality\n"
        "  --scale <10-100>  Requested encoding resolution percent (default: 100)\n"
        "  --signal-url <invite-url> Compatibility mode: connect directly with an invite URL\n"
        "  --host <IP/name>  Direct mode; optional DNS resolution, no server/account/SNI\n"
        "  --port <1-65535>  Direct TLS port (default: 5000)\n"
        "  --direct-key-file <path> 64-hex shared key file (required with --host)\n"
        "Without --host/--signal-url, the account/IP connection window is shown.\n"
        "  --help            Show this help\n";
    MessageBoxA(nullptr, help, "remoe client", MB_OK | MB_ICONINFORMATION);
}

void validate_stream_header(const remoe::protocol::StreamHeader& header, remoe::VideoCodec codec) {
    if (header.magic != remoe::protocol::kStreamMagic ||
        header.version != remoe::protocol::kVersion ||
        header.header_size != sizeof(header)) {
        throw std::runtime_error("host sent an incompatible stream header");
    }
    if (header.codec != remoe::video_codec_wire_value(codec))
        throw std::runtime_error("host stream does not match the negotiated RTP codec");
    const bool valid_profile = codec == remoe::VideoCodec::H264
        ? header.codec_profile > 0 && header.codec_profile <= 0x00ffffffu
        : header.codec_profile == 0;
    if (!valid_profile) {
        throw std::runtime_error("host sent invalid video profile parameters");
    }
    const bool cbr = header.rate_control == remoe::protocol::VideoRateControl::Cbr &&
        header.bitrate_bps >= 1'000'000u && header.quality == 0;
    const bool fixed_quality = codec == remoe::VideoCodec::AV1 &&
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

    [[nodiscard]] std::optional<double> relative_age_ms(std::uint64_t host_timestamp_us,
                                                        std::uint64_t client_present_us) const noexcept {
        std::lock_guard lock(mutex_);
        if (!synchronized_) return std::nullopt;
        return remoe::frame_age_ms_from_rtp_timestamp(
            static_cast<std::int64_t>(client_present_us) + host_minus_client_us_, host_timestamp_us);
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

// Opt-in, buffered sample stream for lab measurements. No per-present disk
// flush and no endpoint credentials. Give each test process its own file.
class ClientPresentTrace {
public:
    explicit ClientPresentTrace(remoe::ClientVideoMode mode) {
        std::wstring path(32768, L'\0');
        const DWORD length = GetEnvironmentVariableW(
            L"REMOE_CLIENT_PRESENT_TRACE", path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return;
        if (length >= path.size()) throw std::runtime_error("Client present trace path is too long");
        path.resize(length);
        stream_.open(std::filesystem::path(path), std::ios::out | std::ios::app);
        if (!stream_) throw std::runtime_error("Could not open the requested client present trace");
        stream_.imbue(std::locale::classic());
        stream_ << "# pid=" << GetCurrentProcessId() << " mode=" << remoe::client_video_mode_name(mode) << '\n'
                << "event,client_monotonic_us,utc_us,host_capture_us,age_ms\n";
        mark("begin");
    }

    ~ClientPresentTrace() {
        if (!stream_.is_open()) return;
        mark("end");
        stream_.close();
        if (!stream_) diagnostic_log().write("Client present trace is incomplete (write failed)");
    }

    void mark(const char* event) {
        if (!stream_.is_open()) return;
        const auto utc_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        stream_ << event << ',' << FrameAgeTracker::now_us() << ',' << utc_us << ",,\n";
    }

    void present(std::uint64_t client_us, std::uint64_t capture_us, std::optional<double> age_ms) {
        if (!stream_.is_open()) return;
        stream_ << "present," << client_us << ",," << capture_us << ',';
        if (age_ms) stream_ << *age_ms;
        stream_ << '\n';
    }

private:
    std::ofstream stream_;
};

bool send_clock_sync(remoe::WebRtcTransport& transport, std::uint32_t sequence) {
    remoe::protocol::ClockSyncRequest request;
    request.sequence = sequence;
    request.client_send_us = FrameAgeTracker::now_us();
    return transport.send_binary(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(&request), sizeof(request)));
}

bool send_control_event(remoe::WebRtcTransport& control,
                        const remoe::protocol::InputEvent& event) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&event);
    return control.send_binary(std::span<const std::uint8_t>(bytes, sizeof(event)));
}

bool send_clipboard_text(remoe::WebRtcTransport& control, std::string_view text,
                         std::uint32_t sequence) {
    auto message = remoe::make_clipboard_message(text, sequence);
    return control.send_binary(message);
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

    bool waiting_for_key_frame() {
        std::lock_guard lock(mutex_);
        return waiting_for_key_frame_;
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
                   std::atomic_bool& first_frame_presented, ClientPresentTrace& trace,
                   bool weak_network, remoe::VideoCodec codec,
                   std::uint32_t stream_width, std::uint32_t stream_height) {
    try {
        auto last_present = std::chrono::steady_clock::now();
        auto last_present_log = last_present;
        bool presentation_stalled = false;
        const auto on_decoded = [&](ID3D11Texture2D* texture, std::uint32_t width,
                                    std::uint32_t height, std::uint64_t timestamp_us) {
            if (window.present(texture, width, height)) {
                last_present = std::chrono::steady_clock::now();
                const auto present_us = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        last_present.time_since_epoch()).count());
                const auto age = frame_age.relative_age_ms(timestamp_us, present_us);
                window.update_frame_age(age.value_or(0.0));
                if (!first_frame_presented) {
                    first_frame_presented = true;
                    window.notify_first_frame();
                    diagnostic_log().write("First " + std::string(remoe::video_codec_name(codec)) +
                        " frame presented: timestamp_us=" +
                        std::to_string(timestamp_us));
                }
                trace.present(present_us, timestamp_us, age);
                if (presentation_stalled) diagnostic_log().write("D3D11 presentation resumed");
                presentation_stalled = false;
            } else {
                const auto now = std::chrono::steady_clock::now();
                if (now - last_present >= std::chrono::seconds(3) &&
                    now - last_present_log >= std::chrono::seconds(3)) {
                    last_present_log = now;
                    presentation_stalled = true;
                    diagnostic_log().write("D3D11 decoded frames not presented (busy/minimized/occluded), silence_ms=" +
                        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - last_present).count()));
                }
            }
        };
        const auto create_decoder = [&] {
            auto decoder = remoe::create_video_decoder(codec, window.device(), on_decoded,
                [](std::string message) { diagnostic_log().write(message); }, stream_width, stream_height);
            diagnostic_log().write("Decoder: " + decoder->implementation_name());
            return decoder;
        };
        auto decoder = create_decoder();
        std::cout << "Decoder: " << decoder->implementation_name() << '\n';

        EncodedFrame frame;
        remoe::Av1SequenceTracker sequence;
        while (queue.pop(frame, *window.running_flag())) {
            if (codec == remoe::VideoCodec::AV1 && weak_network && frame.key_frame && sequence.changed(frame.payload)) {
                frame.reset_decoder = true;
                diagnostic_log().write("AV1 sequence changed; rebuilding decoder before key frame");
            }
            if (frame.reset_decoder) {
                diagnostic_log().write("Resetting decoder at recovered key frame #" +
                                       std::to_string(frame.frame_number));
                decoder.reset();
                decoder = create_decoder();
                std::cerr << "Decoder reset at key frame\n";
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
    const auto request = remoe::make_client_config(options);
    const bool weak_network = options.video_mode == remoe::ClientVideoMode::WeakNetwork;
    const char* requested_mode = remoe::client_video_mode_name(options.video_mode);
    diagnostic_log().write(std::string("Starting client session: requested_video_mode=") + requested_mode +
        ", entry=" + (options.direct_host.empty() ? "signaling" : "direct") +
        ", fps=" + std::to_string(options.fps) +
        ", scale_percent=" + std::to_string(options.scale_percent) +
        ", rate_control=" + (options.fixed_quality ? "fixed_quality" : "cbr") +
        ", quality=" + std::to_string(request.quality) +
        (weak_network ? ", bitrate_ceiling_mbps=" : ", bitrate_mbps=") + std::to_string(options.bitrate_mbps));

    struct ClientSessionState {
        std::mutex mutex;
        std::condition_variable changed;
        std::optional<remoe::protocol::StreamHeader> stream_header;
        std::string error;
        bool closed = false;
        remoe::VideoWindow* window = nullptr;
        EncodedFrameQueue* queue = nullptr;
        remoe::ClientInputSender* input = nullptr;
        std::uint64_t next_frame_number = 0;
        std::chrono::steady_clock::time_point statistics_epoch =
            std::chrono::steady_clock::now();
        std::uint64_t video_bytes = 0;
        std::uint64_t network_bytes = 0;
        std::mutex clipboard_mutex;
        remoe::FileClipboardLog file_clipboard_log = [](std::string_view line) { diagnostic_log().write(line); };
        remoe::FileClipboardTransfer file_clipboard{file_clipboard_log};
        remoe::download::Client download;
        DWORD file_receive_sequence = 0;
        std::atomic<DWORD> clipboard_sequence{GetClipboardSequenceNumber()};
        std::atomic_uint32_t outbound_clipboard_sequence{0};
        FrameAgeTracker frame_age;
        std::atomic_uint32_t clock_sequence{0};
        remoe::VideoChunkAssembler video_assembler;
        remoe::LowLatencyVideoGate video_gate;
        remoe::VideoRecoveryWatchdog video_recovery;
        bool video_data_packets_seen = false;
        bool received_video_data_frame = false;
        bool received_rtp_frame = false;
        std::atomic_bool first_frame_presented{false};
        remoe::ClientHostRate host_rate;
        bool stream_status_v12 = false;
        std::uint32_t host_encode_time_us = 0;
    };
    const auto state = std::make_shared<ClientSessionState>();
    struct SessionVideoSummary {
        ClientSessionState& state;
        const char* requested_mode;
        bool weak_network;
        ~SessionVideoSummary() {
            try {
                std::lock_guard lock(state.mutex);
                const char* path = state.received_rtp_frame
                    ? (state.received_video_data_frame ? "rtp+datachannel" : "rtp")
                    : (state.received_video_data_frame ? "datachannel" : "none");
                std::string result = std::string("Video session result: requested_video_mode=") + requested_mode +
                    ", actual_receive_path=" + path + ", first_frame_presented=" +
                    (state.first_frame_presented ? "yes" : "no");
                if (weak_network) {
                    result += ", last_host_target_bps=";
                    result += state.host_rate.last_target_bps ? std::to_string(state.host_rate.last_target_bps) : "not_reported";
                    result += state.host_rate.target_changed ? ", host_target_change_observed=yes" : ", host_target_change_observed=no";
                }
                diagnostic_log().write(result);
            } catch (...) {
            }
        }
    } video_summary{*state, requested_mode, weak_network};
    ClientPresentTrace present_trace(options.video_mode);
    if (weak_network) {
        diagnostic_log().write("Weak network requests RTP/CBR. Adaptation depends on the Host/encoder; "
            "check the Host log for rejected runtime bitrate changes. Reconnect in low-latency mode if needed.");
    }

    const auto fail = [state](std::string error) {
        std::lock_guard lock(state->mutex);
        if (state->closed) return; // Late sends on a lost transport must not close the retained HWND.
        diagnostic_log().write("Session failure: " + error);
        if (state->error.empty()) state->error = std::move(error);
        if (state->window) state->window->request_close();
        if (state->queue) state->queue->stop();
        state->changed.notify_all();
    };

    const auto request_key_frame = [state, fail] {
        remoe::protocol::InputEvent event;
        event.type = remoe::protocol::InputType::RequestKeyFrame;
        {
            std::lock_guard lock(state->mutex);
            if (!state->input || state->closed || !state->video_recovery.reserve_request()) return false;
            if (state->input->post(event)) return true;
        }
        fail("failed to queue an AV1 key frame request");
        return false;
    };

    remoe::WebRtcTransport::Callbacks control_callbacks;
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
    if (options.receive_audio) {
        auto audio_playback = std::make_shared<remoe::AudioPlayback>([](const char* error) {
            diagnostic_log().write(std::string("Audio playback: ") + error);
        });
        control_callbacks.on_audio_frame = [audio_playback](auto packet, std::uint32_t timestamp) {
            audio_playback->enqueue(std::move(packet), timestamp);
        };
    }
    control_callbacks.on_video_open = [] {
        diagnostic_log().write("Standard video track opened");
        std::cout << "WebRTC standard video track connected\n";
    };
    control_callbacks.on_video_data_open = [] {
        diagnostic_log().write("Low-latency video DataChannel opened");
        std::cout << "WebRTC low-latency video DataChannel connected\n";
    };
    control_callbacks.on_binary = [state, fail, weak_network, ceiling_bps = request.bitrate_bps,
                                   clipboard_files = options.clipboard_files](std::vector<std::uint8_t> message) {
        const auto client_receive_us = FrameAgeTracker::now_us();
        if (message.size() >= sizeof(std::uint32_t)) {
            std::uint32_t magic = 0;
            std::memcpy(&magic, message.data(), sizeof(magic));
            if (magic == remoe::protocol::kStreamStatusMagic) {
                std::lock_guard lock(state->mutex);
                const auto decoded = remoe::protocol::decode_stream_status(message, state->stream_status_v12);
                if (!decoded) return; // Optional telemetry, not a handshake.
                state->host_encode_time_us = decoded->encode_time_us;
                if (state->window) state->window->update_host_encode_time(state->host_encode_time_us);
                const auto previous_target = state->host_rate.last_target_bps;
                if (weak_network && state->host_rate.observe(decoded->rate, ceiling_bps)) {
                    if (previous_target != decoded->rate.media_bitrate_bps ||
                        message.size() == sizeof(remoe::protocol::StreamStatus)) {
                        diagnostic_log().write("Host rate report: target_bps=" + std::to_string(decoded->rate.media_bitrate_bps) +
                            ", pacer_bps=" + std::to_string(decoded->rate.pacing_bitrate_bps) +
                            ", target_change_observed=" + (state->host_rate.target_changed ? "yes" : "no") +
                            ", client_monotonic_us=" + std::to_string(client_receive_us));
                    }
                    if (state->window) {
                        state->window->update_weak_network_status(state->received_rtp_frame,
                            state->host_rate.last_target_bps, state->host_rate.target_changed);
                    }
                }
                return;
            }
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
        if (message.size() >= sizeof(remoe::FileClipboardHeader)) {
            remoe::FileClipboardHeader h;
            std::memcpy(&h, message.data(), sizeof(h));
            if (h.magic == remoe::kFileClipboardMagic) {
                if (!clipboard_files) return;
                if (h.kind >= remoe::download::Request) {
                    state->download.receive(h, std::span<const std::uint8_t>(message).subspan(sizeof(h)));
                    return;
                }
                std::lock_guard lock(state->clipboard_mutex);
                if (h.kind == 1) state->file_receive_sequence = GetClipboardSequenceNumber();
                if (auto path = state->file_clipboard.receive(message)) {
                    if (state->file_receive_sequence != GetClipboardSequenceNumber()) {
                        remoe::log_file_clipboard(state->file_clipboard_log, "publish_skipped_sequence_changed", h);
                    } else if (remoe::write_clipboard_file(*path, state->file_clipboard_log, h)) {
                        state->clipboard_sequence = GetClipboardSequenceNumber();
                    }
                }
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
                std::lock_guard lock(state->clipboard_mutex);
                state->file_clipboard.cancel_receive();
                if (remoe::write_clipboard_text(remoe::clipboard_message_text(message))) {
                    state->clipboard_sequence = GetClipboardSequenceNumber();
                } else {
                    std::cerr << "Could not update the Windows clipboard\n";
                }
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
            state->video_data_packets_seen = true;
            state->video_recovery.packet_received();
            auto assembled = state->video_assembler.consume(
                std::span<const std::uint8_t>(message));
            if (assembled.frame && !state->received_video_data_frame) {
                state->received_video_data_frame = true;
                diagnostic_log().write("First complete AV1 frame received via DataChannel");
            }
            auto decision = state->video_gate.evaluate(
                std::move(assembled.frame), assembled.loss_detected);
            request_recovery = decision.request_key_frame;
            if (request_recovery) state->video_assembler.clear();

            if (decision.frame) {
                EncodedFrame frame;
                frame.frame_number = decision.frame->frame_number;
                frame.timestamp_us = decision.frame->timestamp_us;
                frame.key_frame = decision.frame->key_frame;
                frame.reset_decoder = decision.reset_decoder;
                frame.payload = std::move(decision.frame->payload);
                if (frame.key_frame || frame.payload.size() >= 256 * 1024) {
                    diagnostic_log().write("Low-latency AV1 frame received: frame=" +
                        std::to_string(frame.frame_number) + ", bytes=" +
                        std::to_string(frame.payload.size()) + ", key=" +
                        (frame.key_frame ? "true" : "false") + ", timestamp_us=" +
                        std::to_string(frame.timestamp_us));
                }
                state->video_bytes += frame.payload.size();
                const auto queued = state->queue->push(std::move(frame));
                if (queued == EncodedFrameQueue::PushResult::Queued) state->video_recovery.frame_queued();
                request_recovery |= queued == EncodedFrameQueue::PushResult::RequestKeyFrame;
            }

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
            lock.unlock();
            if (request_recovery && request_key_frame()) {
                diagnostic_log().write("Low-latency video requested a new key frame");
            }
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
                diagnostic_log().write("First complete AV1 frame received via RTP");
                if (weak_network && state->window) {
                    state->window->update_weak_network_status(true,
                        state->host_rate.last_target_bps, state->host_rate.target_changed);
                }
            }
            if (!state->queue || !state->window || !state->input) return;
            EncodedFrame frame;
            frame.frame_number = state->next_frame_number++;
            frame.timestamp_us = timestamp_us;
            frame.key_frame = key_frame;
            frame.payload = std::move(payload);
            if (key_frame || frame.payload.size() >= 256 * 1024) {
                diagnostic_log().write("Encoded AV1 frame received: frame=" +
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
            state->video_recovery.packet_received();
            const auto queued = state->queue->push(std::move(frame));
            if (queued == EncodedFrameQueue::PushResult::Queued) state->video_recovery.frame_queued();
            const bool queue_requested_key_frame = queued == EncodedFrameQueue::PushResult::RequestKeyFrame;
            lock.unlock();
            if (queue_requested_key_frame && request_key_frame()) {
                diagnostic_log().write("Decoder queue requested a new key frame");
            }
        } catch (const std::exception& error) {
            fail(error.what());
        }
    };
    control_callbacks.on_closed = [state, direct = !options.direct_host.empty(), resuming] {
        diagnostic_log().write("WebRTC transport closed");
        std::lock_guard lock(state->mutex);
        state->closed = true;
        if (state->window && state->window->running()) {
            // A minimized or occluded window can have a healthy stream without
            // a successful Present. Only input needs to await the new picture.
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

    if (!options.direct_host.empty()) {
        diagnostic_log().write("Connecting using authenticated direct address (optional DNS, no TLS SNI)");
    }
    Microsoft::WRL::ComPtr<ID3D11Device> video_device;
    if (playback) video_device = playback->device();
    else video_device = remoe::VideoWindow::create_render_device();
    remoe::VideoCodecs codecs{remoe::VideoCodec::AV1};
    if (weak_network && options.codec_preference != remoe::ClientCodecPreference::Legacy) {
        std::vector<remoe::VideoCodec> available;
        for (const auto codec : {remoe::VideoCodec::AV1, remoe::VideoCodec::H265, remoe::VideoCodec::H264}) {
            try {
                const auto probe = remoe::create_video_decoder(codec, video_device.Get(), {},
                    [](std::string message) { diagnostic_log().write(message); });
                diagnostic_log().write("Decoder probe " + std::string(remoe::video_codec_name(codec)) +
                                       ": " + probe->implementation_name());
                available.push_back(codec);
            } catch (const std::exception& error) {
                diagnostic_log().write(std::string(remoe::video_codec_name(codec)) + " decoder unavailable: " + error.what());
            }
        }
        codecs = remoe::client_video_codecs(options.codec_preference, available);
    }
    std::unique_ptr<remoe::WebRtcTransport> control_channel;
    if (resuming) {
        using namespace std::chrono_literals;
        auto connection = std::async(std::launch::async, [&] {
            return remoe::connect_client_transport(options, std::move(control_callbacks), std::move(codecs), 5s);
        });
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
        control_channel = remoe::connect_client_transport(options, std::move(control_callbacks), std::move(codecs));
    }
    const auto codec = control_channel->negotiated_video_codec();
    {
        // Record the negotiated capability before the stream request can trigger a report.
        std::lock_guard lock(state->mutex);
        state->stream_status_v12 = control_channel->has_stream_status_v12();
    }
    if (options.receive_audio) {
        diagnostic_log().write("Opus requested_kbps=" + std::to_string(options.audio_bitrate_kbps) +
            ", negotiated_bps=" + std::to_string(control_channel->audio_bitrate_bps()));
    }
    if (!control_channel->send_binary(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(&request), sizeof(request)))) {
        if (resuming) return 0;
        throw std::runtime_error("failed to send the protocol v11 stream request");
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
        } else if (weak_network) {
            // An older Host may wait for a video DataChannel instead of
            // honoring the RTP request. Do not leave the launcher stuck.
            state->changed.wait_for(lock, std::chrono::seconds(20), header_or_closed);
            if (!state->stream_header) {
                constexpr auto reason = "Weak network: no stream header. The Host may not support this RTP/CBR stream; "
                                        "reconnect in low-latency mode.";
                diagnostic_log().write(reason);
                throw std::runtime_error(reason);
            }
        } else {
            state->changed.wait(lock, header_or_closed);
        }
        if (!state->error.empty()) throw std::runtime_error(state->error);
        if (!state->stream_header) {
            throw std::runtime_error("WebRTC connection closed before the stream header");
        }
        stream_header = *state->stream_header;
    }
    validate_stream_header(stream_header, codec);
    if (stream_header.fps_num != request.fps_num ||
        stream_header.fps_den != request.fps_den ||
        stream_header.bitrate_bps != request.bitrate_bps ||
        stream_header.rate_control != request.rate_control ||
        stream_header.quality != request.quality) {
        throw std::runtime_error(weak_network
            ? "Host did not honor the requested RTP/CBR settings; reconnect in low-latency mode."
            : "host did not honor the requested video parameters");
    }
    std::cout << "Stream: " << remoe::video_codec_name(codec) << ' '
              << stream_header.width << 'x' << stream_header.height << ", "
              << stream_header.fps_num << '/' << stream_header.fps_den << " fps, ";
    if (stream_header.rate_control == remoe::protocol::VideoRateControl::FixedQuality) {
        std::cout << "fixed quality " << stream_header.quality << ", network target "
                  << stream_header.bitrate_bps / 1'000'000.0 << " Mbps\n";
    } else {
        std::cout << stream_header.bitrate_bps / 1'000'000.0
                  << (weak_network ? " Mbps CBR ceiling\n" : " Mbps CBR\n");
    }

    for (int sample = 0; sample < 8; ++sample) {
        if (!send_clock_sync(*control_channel, state->clock_sequence++)) {
            if (resuming) return 0;
            throw std::runtime_error("failed to synchronize clocks with the host");
        }
    }

    remoe::ClientInputSender input([&control_channel, fail](const auto& event) {
        if (send_control_event(*control_channel, event)) return true;
        fail("failed to send a control event");
        return false;
    });
    if (!playback) {
        playback = std::make_unique<remoe::VideoWindow>(stream_header.width, stream_header.height,
                                                        weak_network, codec, video_device.Get());
    }
    auto& window = *playback;
    if (options.clipboard_files) window.set_download_callback([state](HWND owner, bool clicked) {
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
    window.set_input_callback([&input](const remoe::protocol::InputEvent& event) {
        if (input.post(event)) return true;
        diagnostic_log().write("Input queue full or closed; ending session");
        return false;
    });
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
    // On startup failure, detach before destroying playback objects. The
    // transport may still be delivering callbacks until its own destruction.
    struct DetachPlayback {
        ClientSessionState& state;
        remoe::VideoWindow& window;
        ~DetachPlayback() {
            window.detach_session();
            std::lock_guard lock(state.mutex);
            state.window = nullptr;
            state.queue = nullptr;
            state.input = nullptr;
        }
    } detach_playback{*state, window};
    {
        std::lock_guard lock(state->mutex);
        state->window = &window;
        state->input = &input;
        window.update_host_encode_time(state->host_encode_time_us);
        if (weak_network) {
            window.update_weak_network_status(state->received_rtp_frame,
                state->host_rate.last_target_bps, state->host_rate.target_changed);
        }
        state->queue = &queue;
        state->statistics_epoch = std::chrono::steady_clock::now();
        state->video_recovery = remoe::VideoRecoveryWatchdog(state->statistics_epoch);
    }
    remoe::protocol::StreamReady ready;
    if (!control_channel->send_binary(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(&ready), sizeof(ready)))) {
        if (resuming) return 0;
        throw std::runtime_error("failed to acknowledge the WebRTC video stream");
    }
    if (resuming && !window.wait_for_reconnect(0)) return 0;
    {
        std::lock_guard lock(state->mutex);
        if (!state->error.empty()) throw std::runtime_error(state->error);
        if (state->closed) return 0;
        if (resuming) window.resume_playback(codec);
    }
    present_trace.mark("ready");
    std::thread decoder(decode_frames, std::ref(window), std::ref(queue),
                        std::ref(pipeline), std::ref(state->frame_age),
                        std::ref(state->first_frame_presented), std::ref(present_trace), weak_network, codec,
                        stream_header.width, stream_header.height);
    std::atomic_bool clock_running{true};
    std::thread clock_monitor([&] {
        int ticks = 0;
        while (clock_running && control_channel->is_open()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!clock_running) break;
            bool recover_video = false, gate_waiting = false, queue_waiting = false;
            std::int64_t packet_silence = 0, frame_silence = 0;
            {
                std::lock_guard lock(state->mutex);
                if (state->queue && state->window && state->window->running() && !state->closed) {
                    gate_waiting = state->video_data_packets_seen && state->video_gate.waiting_for_key_frame();
                    queue_waiting = state->queue->waiting_for_key_frame();
                    recover_video = state->video_recovery.needs_recovery(gate_waiting || queue_waiting);
                    packet_silence = state->video_recovery.packet_silence_ms();
                    frame_silence = state->video_recovery.frame_silence_ms();
                }
            }
            // Timer recovery must not depend on another packet or user input.
            // Do not clear the assembler and destroy an in-flight recovery key.
            if (recover_video && request_key_frame()) {
                diagnostic_log().write("Video recovery watchdog requested key frame: gate_waiting=" +
                    std::to_string(gate_waiting) + ", queue_waiting=" + std::to_string(queue_waiting) +
                    ", packet_silence_ms=" + std::to_string(packet_silence) +
                    ", queued_frame_silence_ms=" + std::to_string(frame_silence));
            }
            if (++ticks >= 100) {
                ticks = 0;
                if (!send_clock_sync(*control_channel, state->clock_sequence++)) break;
            }
        }
    });
    std::atomic_bool clipboard_running{true};
    std::thread clipboard_monitor([&] {
        while (clipboard_running && control_channel->is_open()) {
            if (auto command = state->download.take_command()) {
                if (!control_channel->send_binary(remoe::make_file_clipboard_message(*command))) {
                    state->download.disconnect();
                    break;
                }
            }
            bool sending = false;
            {
                std::lock_guard lock(state->clipboard_mutex);
                const DWORD current = GetClipboardSequenceNumber();
                const DWORD previous = state->clipboard_sequence.exchange(current);
                if (current != previous) {
                    if (options.clipboard_files) state->file_clipboard.cancel_send();
                    if (remoe::clipboard_has_files()) {
                        if (options.clipboard_files) {
                            if (auto path = remoe::read_clipboard_file(state->file_clipboard_log))
                                state->file_clipboard.offer(*path);
                        }
                    } else if (auto text = remoe::read_clipboard_text(); text &&
                        !send_clipboard_text(*control_channel, *text, state->outbound_clipboard_sequence++)) break;
                }
                if (options.clipboard_files) {
                    if (!state->file_clipboard.pump_batch([&](auto bytes) { return control_channel->send_binary(bytes); },
                                                           [&] { return control_channel->buffered_amount(); })) clipboard_running = false;
                    sending = state->file_clipboard.sending();
                }
            }
            std::this_thread::sleep_for(sending ? remoe::kClipboardFileActivePoll : remoe::kClipboardFileIdlePoll);
        }
    });
    const auto playback_loop_start = std::chrono::steady_clock::now();
    diagnostic_log().write("Playback message loop entered");
    const int result = window.message_loop();
    const auto playback_loop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - playback_loop_start).count();
    diagnostic_log().write(std::string("Playback message loop exited: reason=") + window.loop_exit_reason() +
                           ", result=" + std::to_string(result) + ", elapsed_ms=" + std::to_string(playback_loop_ms));
    window.stop();
    queue.stop();
    clipboard_running = false;
    clock_running = false;
    bool drain_input;
    {
        std::lock_guard lock(state->mutex);
        state->input = nullptr;
        state->window = nullptr;
        state->queue = nullptr;
        drain_input = !state->closed && state->error.empty();
    }
    // WM_CLOSE queues releases for held keys/buttons. Preserve their order
    // on local close, but discard pending input after a disconnect.
    input.stop(drain_input);
    diagnostic_log().write("Session cleanup: transport close begin");
    control_channel->close(); // Signal direct TCP/TLS disconnect before waiting on worker cleanup.
    diagnostic_log().write("Session cleanup: transport closed; joining clipboard monitor");
    clipboard_monitor.join();
    state->download.disconnect();
    diagnostic_log().write("Session cleanup: clipboard joined; joining clock monitor");
    clock_monitor.join();
    diagnostic_log().write("Session cleanup: clock joined; joining decoder");
    decoder.join();
    diagnostic_log().write("Session cleanup: decoder joined");
    {
        std::lock_guard lock(state->mutex);
        if (!state->error.empty()) throw std::runtime_error(state->error);
    }
    diagnostic_log().write("Session cleanup complete");
    pipeline.rethrow_if_failed();
    return result;
}

int run(const remoe::ClientOptions& options) {
    std::unique_ptr<remoe::VideoWindow> playback;
    int result = run_session(options, playback);
    unsigned attempts = 0;
    while (!options.direct_host.empty() && playback && playback->reconnect_requested()) {
        // The broker waits two seconds after a worker exits. Allow for a slower
        // startup, but do not keep reconnecting to a repeatedly closing Host.
        if (attempts == 6) {
            diagnostic_log().write("Direct reconnect exhausted");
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

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    try {
        diagnostic_log().write("remoe_client process started; protocol=" +
                               std::to_string(remoe::protocol::kVersion));
        // wWinMain initializes __wargv only. The option parser expects UTF-8,
        // including the path of a direct connection key file.
        std::vector<std::string> arguments;
        for (int i = 1; i < __argc; ++i) {
            const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, __wargv[i], -1,
                                                 nullptr, 0, nullptr, nullptr);
            if (!size) throw std::runtime_error("Invalid client command line");
            auto& arg = arguments.emplace_back(size, '\0');
            if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, __wargv[i], -1,
                                     arg.data(), size, nullptr, nullptr))
                throw std::runtime_error("Invalid client command line");
            arg.pop_back();
        }
        std::vector<const char*> argv;
        for (const auto& arg : arguments) argv.push_back(arg.c_str());
        const auto options = remoe::parse_client_options(argv);
        if (!options) {
            print_help();
            return 0;
        }
        if (options->signaling_url.empty() && options->direct_host.empty()) {
            remoe::show_client_launcher(options->video_mode, options->codec_preference, [](const remoe::ClientOptions& selection) {
                run(selection);
            });
            return 0;
        }
        return run(*options);
    } catch (const std::exception& error) {
        // Bootstrap errors from the signaling library can contain URL details.
        diagnostic_log().write("Client failed; see the error dialog for details");
        MessageBoxA(nullptr, error.what(), "remoe client error", MB_OK | MB_ICONERROR);
        return 1;
    }
}
