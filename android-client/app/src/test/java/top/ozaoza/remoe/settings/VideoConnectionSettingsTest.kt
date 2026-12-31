package top.ozaoza.remoe.settings

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.ClientConfigCodec
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.VideoRateControl

class VideoConnectionSettingsTest {
    @Test
    fun cbrSettingsKeepRememberedQualityButClearWireQuality() {
        val settings = VideoConnectionSettings(
            fps = 90,
            bitrateMbps = 35,
            scalePercent = 75,
            rateControl = VideoRateControl.CBR,
            quality = 24,
        )

        val config = settings.toClientConfig()
        assertEquals(90, config.fpsNum)
        assertEquals(35_000_000, config.bitrateBps)
        assertEquals(75, config.scalePercent)
        assertEquals(VideoRateControl.CBR, config.rateControl)
        assertEquals(0, config.quality)
        assertEquals(24, settings.quality)
    }

    @Test
    fun fixedQualitySettingsPreserveWireQuality() {
        val config = VideoConnectionSettings(
            rateControl = VideoRateControl.FIXED_QUALITY,
            quality = 18,
        ).toClientConfig()

        assertEquals(VideoRateControl.FIXED_QUALITY, config.rateControl)
        assertEquals(18, config.quality)
    }

    @Test
    fun invalidValuesCannotBePersisted() {
        assertThrows(IllegalArgumentException::class.java) {
            VideoConnectionSettings(fps = 0)
        }
        assertThrows(IllegalArgumentException::class.java) {
            VideoConnectionSettings(quality = 52)
        }
    }

    /**
     * ★ Regression test for a real outage (2026-09-28).
     *
     * `CLIENT_FLAG_CODEC_SELECTION` was added to [VideoConnectionSettings.toClientConfig] while
     * [ClientConfigCodec] kept its old allow-list. Nothing failed at build time — the client simply
     * rejected **its own** config on the way out and every connection died with
     * `invalid ClientConfig scale or flags`.
     *
     * The lesson is that "remember to update both lists" is not a mechanism. Building the config the
     * way the app builds it, and then running it through the encoder the app runs it through, is.
     * Any flag added here without a matching entry in the encoder's allow-list turns this red
     * immediately, at the desk, instead of on a phone.
     */
    @Test
    fun everyAdvertisedFlagSurvivesTheClientConfigEncoder() {
        val settings = listOf(
            VideoConnectionSettings(),
            VideoConnectionSettings(
                fps = 90,
                bitrateMbps = 35,
                scalePercent = 75,
                rateControl = VideoRateControl.FIXED_QUALITY,
                quality = 18,
            ),
        )

        for (value in settings) {
            val config = value.toClientConfig()
            // encode() validates; decode() checks the bytes came back as they left.
            assertEquals(config, ClientConfigCodec.decode(ClientConfigCodec.encode(config)))
        }

        // The features the app actually depends on travelling in this message. Listed explicitly,
        // because dropping one of them is silent: the host just never answers.
        //
        // ★ This test earned its keep on 2026-09-29: CLIENT_FLAG_STREAM_STATUS was added to
        // `toClientConfig()` but not to `ClientConfigCodec`'s `allowedFlags`, and this is what caught
        // it — the eighth instance of the "added a bit, forgot a white list" family. It failed with
        // exactly the message the real connection would have failed with.
        val flags = VideoConnectionSettings().toClientConfig().flags
        for ((name, bit) in listOf(
            "CLIPBOARD_TEXT" to Protocol.CLIENT_FLAG_CLIPBOARD_TEXT,
            "STREAM_STATUS" to Protocol.CLIENT_FLAG_STREAM_STATUS,
            "DISPLAY_MODES" to Protocol.CLIENT_FLAG_DISPLAY_MODES,
            "CODEC_SELECTION" to Protocol.CLIENT_FLAG_CODEC_SELECTION,
        )) {
            assertTrue("ClientConfig no longer advertises $name", flags and bit != 0)
        }
    }
}
