package top.ozaoza.remoe.settings
import android.app.Application
import android.content.Context
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class AudioBitrateSettingsTest {
    @Test fun audioRatePersistsWithoutChangingVideoWireConfig() {
        val context = RuntimeEnvironment.getApplication() as Context
        context.getSharedPreferences("video_connection_settings", Context.MODE_PRIVATE).edit().clear().commit()
        val store = VideoSettingsStore(context)
        assertEquals(96, store.load().audioBitrateKbps)
        val selected = VideoConnectionSettings(audioBitrateKbps = 192)
        store.save(selected)
        assertEquals(selected, VideoSettingsStore(context).load())
        assertEquals(VideoConnectionSettings().toClientConfig(), selected.toClientConfig())
        assertThrows(IllegalArgumentException::class.java) { VideoConnectionSettings(audioBitrateKbps = 5) }
        assertThrows(IllegalArgumentException::class.java) { VideoConnectionSettings(audioBitrateKbps = 511) }
        assertEquals(6, VideoConnectionSettings(audioBitrateKbps = 6).audioBitrateKbps)
        assertEquals(510, VideoConnectionSettings(audioBitrateKbps = 510).audioBitrateKbps)
    }
}
