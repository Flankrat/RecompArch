// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import androidx.core.content.FileProvider
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.progressindicator.LinearProgressIndicator
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicBoolean

/**
 * App updates, as the desktop hub's (ui/updater.h) but the Android way: the app looks at the
 * project's GitHub releases for a newer one with an Android APK (RecompArch-<v>-android-arm64.apk,
 * tools/package_android.sh), offers it, downloads it into its cache, and hands it to Android's
 * installer, which asks the player to confirm. A release of the same version whose APK differs
 * from the installed one (a redone release: GitHub's SHA-256 of the asset against this APK's)
 * counts as newer, as a redone release does on the desktop. Android installs it only if it
 * is signed with the same key as the installed app.
 *
 * In a build with update keys (runtime/update/update_keys.inc) only a file signed with one of them
 * is believed (NativeLibrary.updateCheck, docs/signed-updates.md): it names the newest release, its
 * APK's SHA-256 and the addresses to get it from. That signature is a second one, by another key,
 * beside the APK's own, which Android checks.
 */
object Updater {
    private const val RELEASES = "https://api.github.com/repos/Flankrat/RecompArch/releases?per_page=15"
    private var checkedThisLaunch = false

    /** A release with an APK for this app. */
    class Release(val version: String, val title: String, val notes: String, val commit: String,
                  val apkUrls: List<String>, val apkSize: Long, val sha256: String)

    /** Whether the player wants updates looked for at start (config.ini [System] check_updates, as the hub). */
    private fun wanted(): Boolean =
        NativeLibrary.settingsOpen("")[0].lines().none { it.trim() == "check_updates = false" }

    /** At the app's start: look once per launch, and offer what's found. */
    fun checkAtStart(activity: Activity) {
        if (checkedThisLaunch) return
        checkedThisLaunch = true
        Thread {
            if (!wanted()) return@Thread
            val r = try { newest(false) } catch (_: Exception) { null } ?: return@Thread
            if (isNewer(activity, r)) Handler(Looper.getMainLooper()).post { if (alive(activity)) offer(activity, r) }
        }.start()
    }

    /** Menu > Check for updates: says so either way. */
    fun checkNow(activity: Activity) {
        Thread {
            val (r, error) = try { newest(true) to null } catch (e: Exception) { null to (e.message ?: e.toString()) }
            val newer = r != null && isNewer(activity, r)
            Handler(Looper.getMainLooper()).post {
                if (!alive(activity)) return@post
                when {
                    error != null -> message(activity, activity.getString(R.string.update_check_failed, error))
                    newer -> offer(activity, r!!)
                    else -> message(activity, activity.getString(R.string.update_none, BuildConfig.VERSION_NAME))
                }
            }
        }.start()
    }

    /** The newest release (pre-releases included, as the hub's) that has an Android APK. */
    private fun newest(manual: Boolean): Release? {
        val signed = NativeLibrary.updateCheck(manual)
        return when (signed.firstOrNull()) {
            null -> newestOnGitHub()   // (a build without update keys)
            "offer" -> Release(signed[1].removePrefix("v"), signed[2], signed[3], signed[4],
                signed.drop(7), signed[5].toLong(), signed[6])
            "error" -> throw java.io.IOException(signed[1])
            else -> null
        }
    }

    private fun newestOnGitHub(): Release? {
        val c = URL(RELEASES).openConnection() as HttpURLConnection
        c.connectTimeout = 10_000; c.readTimeout = 20_000
        c.setRequestProperty("Accept", "application/vnd.github+json")
        c.setRequestProperty("User-Agent", "RecompArch-Android/${BuildConfig.VERSION_NAME}")
        val text = try { c.inputStream.use { it.readBytes().decodeToString() } } finally { c.disconnect() }
        val list = JSONArray(text)
        for (i in 0 until list.length()) {
            val r = list.getJSONObject(i)
            if (r.optBoolean("draft")) continue
            val assets = r.optJSONArray("assets") ?: continue
            for (j in 0 until assets.length()) {
                val a = assets.getJSONObject(j)
                val name = a.text("name")
                if (!name.endsWith("-android-arm64.apk")) continue
                val version = r.text("tag_name").removePrefix("v")
                return Release(version, r.text("name"), changesSince(list, version),
                    r.text("target_commitish"), listOf(a.text("browser_download_url")), a.optLong("size"),
                    a.text("digest").removePrefix("sha256:"))
            }
        }
        return null
    }

    /** What changed since this app's version, up to the offered one: each newer release's own
     *  "## New in <version>" section, newest first (a player who skipped versions sees them
     *  all). Releases up to 0.1.27 also described the program and repeated every earlier
     *  version's changes in their notes; notes with no such section are taken whole. A rebuilt
     *  release of this same version shows its own section. */
    private fun changesSince(list: JSONArray, offered: String): String {
        val parts = mutableListOf<Pair<String, String>>()
        for (i in 0 until list.length()) {
            val r = list.getJSONObject(i)
            if (r.optBoolean("draft")) continue
            val v = r.text("tag_name").removePrefix("v")
            val mine = compare(v, BuildConfig.VERSION_NAME)
            if (compare(v, offered) > 0 || mine < 0 || (mine == 0 && compare(offered, v) != 0)) continue
            val body = r.text("body")
            val at = body.indexOf("## New in $v")
            val own = if (at < 0) body else body.substring(at).let { s ->
                val end = s.indexOf("\n## ", 1)
                if (end < 0) s else s.substring(0, end)
            }
            if (own.isNotBlank()) parts += v to own.trim()
        }
        return parts.sortedWith { a, b -> compare(b.first, a.first) }.joinToString("\n\n") { it.second }
    }

    /** A text field of GitHub's answer, "" when it is missing or null (optString gives the
     *  word "null" for a JSON null: release notes showed it) */
    private fun JSONObject.text(key: String): String = if (isNull(key)) "" else optString(key)

    /** Whether a dialog may still be shown in this activity (a check or download can end after
     *  the player left it; showing one then crashes the app) */
    private fun alive(activity: Activity) = !activity.isFinishing && !activity.isDestroyed

    /** Newer than this app: a higher version, or the same version with a different APK (a
     *  redone release: GitHub's SHA-256 of its APK against this installed APK's own). */
    private fun isNewer(activity: Activity, r: Release): Boolean {
        val c = compare(r.version, BuildConfig.VERSION_NAME)
        if (c != 0) return c > 0
        if (r.sha256.length != 64) return false
        val mine = try { sha256(File(activity.applicationInfo.sourceDir)) } catch (_: Exception) { return false }
        return !mine.equals(r.sha256, ignoreCase = true)
    }

    private fun sha256(f: File): String {
        val sha = MessageDigest.getInstance("SHA-256")
        f.inputStream().buffered(1 shl 16).use { input ->
            val buf = ByteArray(1 shl 16)
            while (true) { val n = input.read(buf); if (n < 0) break; sha.update(buf, 0, n) }
        }
        return sha.digest().joinToString("") { "%02x".format(it) }
    }

    /** Versions as numbers, part by part ("0.10.1" > "0.9"); a pre-release suffix after '-' is ignored. */
    private fun compare(a: String, b: String): Int {
        val x = a.substringBefore('-').split('.').map { it.toIntOrNull() ?: 0 }
        val y = b.substringBefore('-').split('.').map { it.toIntOrNull() ?: 0 }
        for (i in 0 until maxOf(x.size, y.size)) {
            val d = (x.getOrElse(i) { 0 }).compareTo(y.getOrElse(i) { 0 })
            if (d != 0) return d
        }
        return 0
    }

    private fun offer(activity: Activity, r: Release) {
        val same = compare(r.version, BuildConfig.VERSION_NAME) == 0
        MaterialAlertDialogBuilder(activity)
            .setTitle(activity.getString(if (same) R.string.update_rebuilt else R.string.update_available, r.version))
            .setMessage(r.notes.take(3000).ifEmpty { r.title })
            .setPositiveButton(R.string.update_download) { _, _ -> download(activity, r) }
            .setNegativeButton(R.string.report_later, null)
            .show()
    }

    /** Downloads the APK into the cache from the first address that gives the right file (checked
     *  against its size and SHA-256, signed or GitHub's), then installs it. */
    private fun download(activity: Activity, r: Release) {
        val bar = LinearProgressIndicator(activity).apply { max = 1000; setPadding(60, 40, 60, 0) }
        // (set on the UI thread, read by the download's: an AtomicBoolean so the download sees it)
        val cancel = AtomicBoolean(false)
        val dialog = MaterialAlertDialogBuilder(activity).setTitle(activity.getString(R.string.update_downloading, r.version))
            .setView(bar).setCancelable(false).setNegativeButton(R.string.cancel) { _, _ -> cancel.set(true) }.show()
        val ui = Handler(Looper.getMainLooper())
        Thread {
            val dir = File(activity.cacheDir, "updates").apply { mkdirs() }
            val apk = File(dir, "RecompArch-${r.version}.apk")
            var error: String? = activity.getString(R.string.update_incomplete)
            for (url in r.apkUrls) {
                error = try { fetchApk(activity, r, url, apk, cancel) { ui.post { bar.progress = it } } }
                    catch (e: Exception) { e.message ?: e.toString() }
                if (error == null || cancel.get()) break
            }
            if (cancel.get()) error = ""
            ui.post {
                if (!alive(activity)) return@post
                dialog.dismiss()
                when {
                    error == null -> install(activity, apk)
                    error.isNotEmpty() -> message(activity, activity.getString(R.string.update_failed, error))
                }
            }
        }.start()
    }

    /** One address's APK into the file apk: null when it is the right one, "" when canceled, else
     *  what was wrong. progress: 0 to 1000. */
    private fun fetchApk(activity: Activity, r: Release, url: String, apk: File, cancel: AtomicBoolean, progress: (Int) -> Unit): String? {
        val c = URL(url).openConnection() as HttpURLConnection
        c.connectTimeout = 10_000; c.readTimeout = 60_000
        c.setRequestProperty("User-Agent", "RecompArch-Android/${BuildConfig.VERSION_NAME}")
        val sha = MessageDigest.getInstance("SHA-256")
        var done = 0L
        c.inputStream.use { input ->
            apk.outputStream().use { out ->
                val buf = ByteArray(1 shl 16)
                while (!cancel.get()) {
                    val n = input.read(buf)
                    if (n < 0) break
                    // (no longer than the release says: the rest of a wrong file isn't taken)
                    if (r.apkSize > 0 && done + n > r.apkSize) { done = -1; break }
                    out.write(buf, 0, n); sha.update(buf, 0, n); done += n
                    if (r.apkSize > 0) progress((done * 1000 / r.apkSize).toInt())
                }
            }
        }
        c.disconnect()
        val hex = sha.digest().joinToString("") { "%02x".format(it) }
        return when {
            cancel.get() -> ""
            done < 0 -> activity.getString(R.string.update_damaged)
            r.apkSize > 0 && done != r.apkSize -> activity.getString(R.string.update_incomplete)
            // no checksum from GitHub: nothing to check the APK against, so it isn't installed
            r.sha256.length != 64 -> activity.getString(R.string.update_unchecked)
            !hex.equals(r.sha256, ignoreCase = true) -> activity.getString(R.string.update_damaged)
            else -> null
        }
    }

    /** Android's installer, with the downloaded APK (it asks the player to confirm). The first
     *  time, Android asks to allow this app to install apps: its settings page is opened first. */
    private fun install(activity: Activity, apk: File) {
        if (!activity.packageManager.canRequestPackageInstalls()) {
            MaterialAlertDialogBuilder(activity)
                .setMessage(R.string.update_allow)
                .setPositiveButton(R.string.update_open_settings) { _, _ ->
                    activity.startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:${activity.packageName}")))
                }
                .setNegativeButton(android.R.string.cancel, null).show()
            pending = apk
            return
        }
        val uri = FileProvider.getUriForFile(activity, "${activity.packageName}.files", apk)
        activity.startActivity(Intent(Intent.ACTION_VIEW).setDataAndType(uri, "application/vnd.android.package-archive")
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK))
    }

    /** A downloaded update waiting for the permission to install apps (installed on return). */
    private var pending: File? = null

    fun resumePending(activity: Activity) {
        val apk = pending ?: return
        if (activity.packageManager.canRequestPackageInstalls() && apk.isFile) { pending = null; install(activity, apk) }
    }

    private fun message(activity: Activity, text: String) {
        MaterialAlertDialogBuilder(activity).setMessage(text).setPositiveButton(android.R.string.ok, null).show()
    }
}
