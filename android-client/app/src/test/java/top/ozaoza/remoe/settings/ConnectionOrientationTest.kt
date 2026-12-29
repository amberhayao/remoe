package top.ozaoza.remoe.settings

import android.content.pm.ActivityInfo
import org.junit.Assert.assertEquals
import org.junit.Test

class ConnectionOrientationTest {
    @Test fun usesTheLastStableAxisAtConnection() {
        val sensor = ConnectionOrientation()
        val setting = RemoteControlSettings().orientation
        assertEquals(RemoteOrientation.AT_CONNECT, setting)
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT, sensor.requested(setting))
        sensor.update(-7f, 2f)
        val entered = sensor.requested(setting)
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE, entered)
        sensor.update(0.2f, -0.8f)
        sensor.update(Float.NaN, 3f)
        assertEquals(entered, sensor.requested(setting))
        sensor.update(-1f, -8f)
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT, sensor.requested(setting))
    }

    @Test fun explicitOrientationAndContinuousRotationAreNeverOverridden() {
        val sensor = ConnectionOrientation()
        sensor.update(8f, 1f)
        for (mode in listOf(RemoteOrientation.AUTO, RemoteOrientation.LANDSCAPE, RemoteOrientation.PORTRAIT)) {
            assertEquals(mode.requested, sensor.requested(mode))
        }
    }
}
