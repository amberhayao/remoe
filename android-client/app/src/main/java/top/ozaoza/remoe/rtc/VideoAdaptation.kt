package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.SessionExtension
import top.ozaoza.remoe.protocol.VideoRateControl

internal fun videoAdaptationExtensions(
    rateControl: VideoRateControl,
    weakNetwork: Boolean,
    dynamicResolution: Boolean,
    offersAv1: Boolean,
): Set<SessionExtension> = buildSet {
    if (rateControl == VideoRateControl.CBR) {
        if (weakNetwork) add(SessionExtension.WEAK_NETWORK)
        if (dynamicResolution && offersAv1) add(SessionExtension.ADAPTIVE_RESOLUTION)
    }
}
