#pragma once

#include <stdexcept>

namespace remoe {

// Only local, fixed messages may cross the direct-session UI boundary.
// Raw peer responses, endpoint details and TLS diagnostics stay out of it.
class ClientSessionError final : public std::runtime_error {
public:
    enum Stage {
        Dns, Tcp, TcpTimeout, Tls, Negotiation, NegotiationWithoutAv1,
        Graphics, NoDecoder, Control, StreamHeader, StreamSettings,
        Av1Playback, H265Playback, H264Playback, Interrupted
    };
    explicit ClientSessionError(Stage value) : std::runtime_error(message(value)), stage(value) {}
    const Stage stage;
private:
    static const char* message(Stage stage) noexcept {
        switch (stage) {
        case Dns: return "无法解析主机地址，请检查域名和 DNS。";
        case Tcp: return "TCP 连接失败，请检查直连端口、主机服务和防火墙。";
        case TcpTimeout: return "TCP 连接超时，请检查网络和主机端口是否可达。";
        case Tls: return "TCP 已连接，但 TLS 认证未完成。请核对直连密钥和主机服务。";
        case Negotiation: return "直连认证已通过，但 WebRTC 协商失败。请检查两端编解码支持和 UDP 连通性。";
        case NegotiationWithoutAv1: return "直连认证已通过，但 WebRTC 协商失败。本机未检测到 AV1 解码器，请确认主机支持 H.265 或 H.264。";
        case Graphics: return "无法创建视频设备，请检查显卡驱动和 Direct3D 11 支持。";
        case NoDecoder: return "未检测到可用的 AV1、H.265 或 H.264 解码器，请检查显卡驱动和系统视频扩展。";
        case Control: return "已连接，但控制协议协商失败。请检查两端版本是否兼容。";
        case StreamHeader: return "控制通道已建立，但未收到有效的视频流信息。请检查主机编码器和视频模式。";
        case StreamSettings: return "主机未接受当前视频参数，请检查帧率、码率和画质设置。";
        case Av1Playback: return "AV1 视频解码或显示失败，请检查显卡驱动，或在主机支持时改选 H.265 / H.264。";
        case H265Playback: return "H.265 视频解码或显示失败，请检查 HEVC 扩展或改选其他编码。";
        case H264Playback: return "H.264 视频解码或显示失败，请检查显卡驱动或改选其他编码。";
        case Interrupted: return "直连中断，自动重连未成功。请检查主机状态。";
        }
        return "会话异常结束。";
    }
};

} // namespace remoe
