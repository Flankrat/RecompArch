// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.app.Activity
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.view.Surface

/**
 * Motion controls: the phone's accelerometer and gyroscope as a motion controller (the core's
 * "Phone" device, and player 1's Wii Remote without a mapping: input/motion.cpp), the phone held
 * sideways and facing the player, like a controller pointing at the screen. Read only while the
 * screen using them is shown (start / stop) and the app's Motion controls setting is on. Sent as
 * a DSU controller sends its motion (NativeLibrary.setMotion), so the core reads it the same way.
 */
class MotionSensors(private val activity: Activity) : SensorEventListener {
    private val sensors = activity.getSystemService(Activity.SENSOR_SERVICE) as SensorManager
    private val accel = FloatArray(3)
    private val gyro = FloatArray(3)
    private var haveAccel = false
    private var running = false

    /** Whether the phone has the sensors at all (an accelerometer; the gyroscope aims the pointer). */
    val available: Boolean get() = sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER) != null

    fun start() {
        if (running || !AppSettings.motion(activity)) return
        running = true
        sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)?.let { sensors.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME) }
        sensors.getDefaultSensor(Sensor.TYPE_GYROSCOPE)?.let { sensors.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME) }
    }

    fun stop() {
        if (running) sensors.unregisterListener(this)
        running = false
        haveAccel = false
        NativeLibrary.setMotion(false, 0f, 0f, 0f, 0f, 0f, 0f)
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    override fun onSensorChanged(e: SensorEvent) {
        // the sensors' axes are the phone's (as held upright); turned to the screen's as it is
        // shown now (x right, y up, z out of the screen towards the player)
        val (x, y) = when (activity.display?.rotation ?: Surface.ROTATION_0) {
            Surface.ROTATION_90 -> -e.values[1] to e.values[0]
            Surface.ROTATION_180 -> -e.values[0] to -e.values[1]
            Surface.ROTATION_270 -> e.values[1] to -e.values[0]
            else -> e.values[0] to e.values[1]
        }
        val z = e.values[2]
        when (e.sensor.type) {
            Sensor.TYPE_ACCELEROMETER -> {
                // Android gives the push against gravity in m/s², a DSU controller gravity's own
                // pull in g: the other way round
                accel[0] = -x / SensorManager.GRAVITY_EARTH
                accel[1] = -y / SensorManager.GRAVITY_EARTH
                accel[2] = -z / SensorManager.GRAVITY_EARTH
                haveAccel = true
            }
            Sensor.TYPE_GYROSCOPE -> {
                // radians/s about each axis -> degrees/s: pitch up (about x), yaw right (about -y),
                // roll (about -z, the way the phone points)
                val deg = (180.0 / Math.PI).toFloat()
                gyro[0] = x * deg
                gyro[1] = -y * deg
                gyro[2] = -z * deg
            }
            else -> return
        }
        if (haveAccel) NativeLibrary.setMotion(true, accel[0], accel[1], accel[2], gyro[0], gyro[1], gyro[2])
    }
}
