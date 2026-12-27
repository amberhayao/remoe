package top.ozaoza.remoe.settings

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import kotlin.math.abs

/** Sample while choosing a computer, then keep the axis fixed for this connection. */
internal class ConnectionOrientation : SensorEventListener {
    private var manager: SensorManager? = null
    private var held = RemoteOrientation.PORTRAIT

    fun requested(setting: RemoteOrientation) =
        if (setting == RemoteOrientation.AT_CONNECT) held.requested else setting.requested

    fun watch(context: Context, enable: Boolean) {
        if (!enable) {
            manager?.unregisterListener(this)
            manager = null
            return
        }
        if (manager != null) return
        val sensors = context.getSystemService(SensorManager::class.java) ?: return
        val sensor = sensors.getDefaultSensor(Sensor.TYPE_GRAVITY)
            ?: sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER) ?: return
        if (sensors.registerListener(this, sensor, SensorManager.SENSOR_DELAY_NORMAL)) manager = sensors
    }

    override fun onSensorChanged(event: SensorEvent) {
        if (manager != null && event.values.size >= 2) update(event.values[0], event.values[1])
    }

    internal fun update(x: Float, y: Float) {
        // A flat phone has no reliable in-plane direction. Keep the last stable reading.
        if (!x.isFinite() || !y.isFinite() || (abs(x) < 1.5f && abs(y) < 1.5f)) return
        held = if (abs(y) >= abs(x)) RemoteOrientation.PORTRAIT else RemoteOrientation.LANDSCAPE
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) = Unit
}
