// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import java.io.File

/**
 * The webcam's pose models (runtime/motion/pose_onnx.h; the MediaPipe person detector and pose
 * model, Apache-2.0), shipped in the APK's assets/pose and copied into the app's folder (pose/),
 * where the game's native code reads them. Copied only when the player picks Webcam for a game
 * (SettingsActivity), and again when the APK brings different ones; nothing is loaded here.
 * ONNX Runtime itself is libonnxruntime.so in the native library folder.
 */
object PoseModels {
    private val files = listOf("person_detection_mediapipe_2023mar.onnx", "pose_estimation_mediapipe_2023mar.onnx")

    fun ensure(context: Context) {
        val dir = File(context.filesDir, "pose")
        dir.mkdirs()
        for (name in files) {
            val out = File(dir, name)
            try {
                val size = context.assets.openFd("pose/$name").use { it.length }
                if (out.isFile && out.length() == size) continue
            } catch (_: Exception) {
                // (a compressed asset has no file descriptor: copy it to be sure)
            }
            try {
                context.assets.open("pose/$name").use { input ->
                    val part = File(dir, "$name.part")
                    part.outputStream().use { input.copyTo(it) }
                    part.renameTo(out)
                }
            } catch (_: Exception) {
                // (an APK without the models: the game says "no pose model" and plays with the controls)
            }
        }
    }
}
