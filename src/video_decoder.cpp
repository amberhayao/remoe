#include "video_decoder.h"

#include "mf_decoder.h"
#include "nv_decoder.h"
#include "vpl_decoder.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace remoe {
namespace {

// ★ Defined and used inside this one translation unit, so the anonymous namespace is fine.
// Do NOT repeat the stage-3 mistake: declaring a function in an anonymous namespace and
// defining it in another TU can never match — the symbol gets mangled with the anonymous
// namespace name and the link fails with a bare "function not defined". The rule is that a
// declaration and its definition must sit in the same namespace; "only this TU uses it" is
// expressed by the anonymous namespace, not by splitting a declaration across files.

std::unique_ptr<VideoDecoder> make_nv_decoder(VideoCodec codec, ID3D11Device* device,
                                              VideoDecoder::FrameCallback callback,
                                              VideoDecoder::DiagnosticCallback diagnostic,
                                              std::uint32_t /*stream_width*/,
                                              std::uint32_t /*stream_height*/) {
    // NvDecoder derives the frame size from the bitstream, so the hint is genuinely unused here.
    return std::make_unique<NvDecoderAdapter>(codec, device, std::move(callback),
                                              std::move(diagnostic));
}

std::unique_ptr<VideoDecoder> make_vpl_decoder(VideoCodec codec, ID3D11Device* device,
                                               VideoDecoder::FrameCallback callback,
                                               VideoDecoder::DiagnosticCallback diagnostic,
                                               std::uint32_t /*stream_width*/,
                                               std::uint32_t /*stream_height*/) {
    // oneVPL parses the header itself, so the hint is unused here too.
    return std::make_unique<VplDecoder>(codec, device, std::move(callback),
                                        std::move(diagnostic));
}

std::unique_ptr<VideoDecoder> make_mf_decoder(VideoCodec codec, ID3D11Device* device,
                                              VideoDecoder::FrameCallback callback,
                                              VideoDecoder::DiagnosticCallback diagnostic,
                                              std::uint32_t stream_width,
                                              std::uint32_t stream_height) {
    // ★ This is the one backend that NEEDS the hint — see the note in video_decoder.h.
    return std::make_unique<MfVideoDecoder>(codec, device, std::move(callback),
                                            std::move(diagnostic), stream_width, stream_height);
}

// Backends in preference order.
//
// 1. NVIDIA first: it is the backend that works on a machine with an NVIDIA card and no Intel
//    adapter, which is exactly where the original single-backend chain failed — and it matches
//    this project's host side, where NVENC encodes what NVDEC decodes.
//
// 2. ★ Media Foundation second — and this ordering is a MEASUREMENT, not a preference. On the
//    Intel-only target machine (i3-9100 / UHD 630) oneVPL turned out to be a FALSE POSITIVE:
//      * probing uses a bare D3D11 device, so MFXVideoCORE_SetHandle(D3D11) returns -16, oneVPL
//        is skipped, and Media Foundation answers the capability question correctly;
//      * the real session uses video_window's device, which is created WITH
//        D3D11_CREATE_DEVICE_VIDEO_SUPPORT — where the very same SetHandle SUCCEEDS. oneVPL was
//        therefore selected, and only then failed at MFXVideoDECODE_Init with -15.
//    A backend that constructs successfully and decodes nothing must never sit ahead of one
//    that works. "Reported usable, dies on the first frame" is the worst possible priority.
//    MF is also the only backend that adapts per machine: whichever decoder MFTs the system has
//    is what it can decode, which is the same shape as the codec negotiation itself.
//
// 3. Intel oneVPL LAST, kept as the fallback for a machine where nothing else exists. Where it
//    genuinely works (Gen12+, with the modern oneVPL GPU Runtime) it is a hardware decoder and
//    would be the better choice — but that is an ASSUMPTION, whereas "Gen9 constructs and then
//    fails" is MEASURED. Revisit this order once a Gen12+ machine can be tested.
using BackendFactory = std::unique_ptr<VideoDecoder> (*)(VideoCodec, ID3D11Device*,
                                                         VideoDecoder::FrameCallback,
                                                         VideoDecoder::DiagnosticCallback,
                                                         std::uint32_t, std::uint32_t);

enum class BackendKind { Nvidia, Vpl, MediaFoundation };

struct Backend {
    const char* name;
    BackendFactory create;
    BackendKind kind; // which DecoderSupport flag this backend fills
};

constexpr Backend kBackends[] = {
    {"NVIDIA NvDecoder", make_nv_decoder, BackendKind::Nvidia},
    {"Media Foundation", make_mf_decoder, BackendKind::MediaFoundation},
    {"Intel oneVPL", make_vpl_decoder, BackendKind::Vpl},
};

} // namespace

std::unique_ptr<VideoDecoder> create_video_decoder(VideoCodec codec, ID3D11Device* device,
                                                   VideoDecoder::FrameCallback callback,
                                                   VideoDecoder::DiagnosticCallback diagnostic,
                                                   std::uint32_t stream_width,
                                                   std::uint32_t stream_height) {
    if (device == nullptr) {
        throw std::invalid_argument("cannot create a VideoDecoder without a D3D11 device");
    }

    std::string reasons;
    for (const Backend& backend : kBackends) {
        try {
            auto decoder = backend.create(codec, device, callback, diagnostic, stream_width,
                                          stream_height);
            std::cout << "Selected " << codec_name(codec) << " decoder: "
                      << decoder->implementation_name() << '\n';
            return decoder;
        } catch (const std::exception& error) {
            if (!reasons.empty()) reasons += "; ";
            reasons += std::string(backend.name) + ": " + error.what();
        }
    }

    // Every backend's reason is named, so "no picture" is never the whole message (rule: a
    // failure has to be readable, and an unavailable capability has to be visible).
    throw std::runtime_error(std::string("no ") + std::string(codec_name(codec)) +
                             " decoder is available on this machine — " + reasons);
}

std::vector<DecoderSupport> probe_video_decoders(ID3D11Device* device) {
    std::vector<DecoderSupport> support;
    support.reserve(3);
    for (const VideoCodec codec : {VideoCodec::Av1, VideoCodec::H265, VideoCodec::H264}) {
        DecoderSupport entry;
        entry.codec = codec;
        if (device == nullptr) {
            entry.reason = "no D3D11 device";
            support.push_back(std::move(entry));
            continue;
        }
        std::string failures;
        for (const Backend& backend : kBackends) {
            try {
                // Probing has no stream dimensions to offer: it answers "can this machine build
                // a decoder for this codec at all", not "will this exact stream decode".
                auto decoder = backend.create(codec, device, {}, {}, 0, 0);
                switch (backend.kind) {
                case BackendKind::Nvidia: entry.nvidia = true; break;
                case BackendKind::Vpl: entry.vpl = true; break;
                case BackendKind::MediaFoundation: entry.mf = true; break;
                }
                // ★ Every working backend is named, not just the first. Knowing a machine has
                // TWO usable backends matters — it is how you tell "the preferred one broke"
                // from "there was only ever one". The failing side already lists every reason,
                // so this keeps the two halves symmetric.
                if (entry.reason.empty()) {
                    entry.reason = decoder->implementation_name();
                } else if (entry.reason.find(decoder->implementation_name()) == std::string::npos) {
                    entry.reason += "; also " + decoder->implementation_name();
                }
            } catch (const std::exception& error) {
                if (!failures.empty()) failures += "; ";
                failures += std::string(backend.name) + ": " + error.what();
            }
        }
        if (entry.reason.empty()) entry.reason = failures;
        support.push_back(std::move(entry));
    }
    return support;
}

} // namespace remoe
