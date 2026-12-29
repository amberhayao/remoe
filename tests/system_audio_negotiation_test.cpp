#include "opus_bitrate.h"
#include <array>
#include <cstdlib>
#include <iostream>

namespace {
void require(bool ok, const char* message) {
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}
}

int main() {
    using namespace remoe;
    const std::array<std::string, 1> standard{opus_fmtp(96000)};
    const std::array<std::string, 1> high{"maxaveragebitrate=128000"};
    const std::array<std::string, 1> low{" stereo=1; MAXAVERAGEBITRATE = 64000 "};
    const std::array<std::string, 1> broken{"maxaveragebitrate=96000garbage"};
    const std::array<std::string, 1> overflow{"maxaveragebitrate=999999999999"};
    const std::array<std::string, 2> duplicate{"maxaveragebitrate=96000", "MAXAVERAGEBITRATE=64000"};
    const std::array<std::string, 1> out_of_range{"maxaveragebitrate=5999"};
    const std::array<std::string, 1> above_range{"maxaveragebitrate=510001"};
    const std::array<std::string, 1> minimum{opus_fmtp(kMinOpusBitrate)};
    const std::array<std::string, 1> maximum{opus_fmtp(kMaxOpusBitrate)};
    require(standard[0] == "minptime=10;stereo=1;sprop-stereo=1;maxaveragebitrate=96000", "SDP format");
    require(system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", standard) == 96000, "Android offer");
    require(system_audio_send_bitrate(true, true, 109, "OpUs", 48000, "2", high) == 128000, "select requested bitrate / dynamic PT");
    require(system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", minimum) == 6000, "minimum cap");
    require(system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", maximum) == 510000, "maximum cap");
    require(system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", low) == 64000, "peer cap");
    require(system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", {}) == 96000, "default cap");
    require(!system_audio_send_bitrate(false, true, 111, "opus", 48000, "2", standard), "local consent");
    require(!system_audio_send_bitrate(true, false, 111, "opus", 48000, "2", standard), "remote recvonly");
    require(!system_audio_send_bitrate(true, true, 128, "opus", 48000, "2", standard), "invalid PT");
    require(!system_audio_send_bitrate(true, true, 111, "PCMU", 48000, "2", standard), "wrong codec");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 44100, "2", standard), "wrong clock");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 48000, "1", standard), "wrong channels");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", broken), "trailing garbage");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", overflow), "overflow cap");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", duplicate), "duplicate cap");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", out_of_range), "invalid cap");
    require(!system_audio_send_bitrate(true, true, 111, "opus", 48000, "2", above_range), "cap above maximum");
    std::cout << "System audio negotiation assertions passed\n";
}
