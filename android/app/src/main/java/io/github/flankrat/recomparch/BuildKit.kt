// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import java.io.File
import java.util.zip.ZipInputStream

/**
 * The build kit in the app's folder: the scripts, recipes and runtime sources, Python's
 * standard library and clang's headers, which come in the APK as one zip (assets/kit.zip,
 * tools/package_android.sh) and are unpacked when the APK brings a different one. Python and
 * clang/lld themselves are programs in the native library folder (Android runs nothing else).
 */
object BuildKit {
    // (shipped-shadercache: compiled shaders the renderer reads, renderer.cpp ShippedShaderCacheDir)
    // (ndk, cmake and the kit's files in cores/: the Xbox 360 build kit, in an APK built with it,
    // tools/package_android.sh -x; cores/ itself also holds the imported libraries of a
    // developer's build, cores/x360/<program's name>/, which stay: only what the kit has there goes)
    private val parts = listOf("tools", "runtime", "recipes", "python", "llvm", "shipped-shadercache", "ndk", "cmake",
                               "cores/kit_stamp.txt")
    private const val KIT_CORES = "cores/x360/"
    private const val STAMP = "kit_version.txt"

    /** Whether the APK has a kit at all (one built without clang/lld for Android has none). */
    fun inApk(context: Context) = try { context.assets.open("kit.zip").close(); true } catch (_: Exception) { false }

    /** The kit the APK has, as its stamp says ("" without one). */
    private fun apkStamp(context: Context): String = try {
        ZipInputStream(context.assets.open("kit.zip")).use { zip ->
            generateSequence { zip.nextEntry }.firstOrNull { it.name == STAMP }?.let { zip.readBytes().decodeToString().trim() } ?: ""
        }
    } catch (_: Exception) { "" }

    /** Whether the unpacked kit is the APK's. */
    fun upToDate(context: Context): Boolean {
        val have = File(context.filesDir, STAMP).takeIf { it.isFile }?.readText()?.trim() ?: return false
        return have == apkStamp(context)
    }

    /** Unpacks the APK's kit over the old one (its parts removed first, so nothing old lingers).
     *  progress(done, total) as it goes. Blocks: call it on a worker thread. */
    fun unpack(context: Context, progress: (Int, Int) -> Unit) {
        val dir = context.filesDir
        File(dir, STAMP).delete()
        for (p in parts) File(dir, p).deleteRecursively()
        // the Xbox 360 core's project and SDK: what the new kit has at the top of cores/x360/
        // (sdk/, host/, templates/, CMakeLists.txt ...), and what an older kit had there besides
        // (named in its cores/x360/kit-files.txt)
        val names = ZipInputStream(context.assets.open("kit.zip")).use { z -> generateSequence { z.nextEntry }.map { it.name }.toList() }
        val total = names.size
        val tops = names.filter { it.startsWith(KIT_CORES) }.map { it.removePrefix(KIT_CORES).substringBefore('/') }.toMutableSet()
        File(dir, KIT_CORES + "kit-files.txt").takeIf { it.isFile }?.readLines()?.filter { it.isNotBlank() }?.let { tops.addAll(it) }
        for (t in tops) if (t.isNotEmpty() && !t.contains("..")) File(dir, KIT_CORES + t).deleteRecursively()
        var done = 0
        val root = dir.canonicalPath + File.separator
        ZipInputStream(context.assets.open("kit.zip").buffered(1 shl 16)).use { zip ->
            while (true) {
                val e = zip.nextEntry ?: break
                val out = File(dir, e.name)
                if (!out.canonicalPath.startsWith(root)) continue   // (only inside the app's folder)
                if (e.isDirectory) out.mkdirs()
                else {
                    out.parentFile?.mkdirs()
                    // the stamp last: a kit cut off halfway is unpacked again next time
                    if (e.name == STAMP) File(dir, "$STAMP.new").outputStream().use { zip.copyTo(it) }
                    else out.outputStream().use { zip.copyTo(it) }
                }
                if (++done % 50 == 0) progress(done, total)
            }
        }
        File(dir, "$STAMP.new").renameTo(File(dir, STAMP))
        progress(total, total)
    }
}
