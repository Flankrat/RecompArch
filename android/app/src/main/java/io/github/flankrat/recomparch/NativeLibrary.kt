// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.app.Activity
import android.view.Surface
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * The core library's calls (librecomparch.so, runtime/platform/android/jni.cpp and app_jni.cpp)
 * and the one it makes back (showMessage). Both processes load it: the app's screens use the
 * game list and installer calls, the game's process (GameActivity) runs the game.
 */
object NativeLibrary {
    init {
        System.loadLibrary("recomparch")
    }

    // ---- both processes
    /** The app's own folder (filesDir): games, settings, saves and game code live under it. */
    @JvmStatic external fun setAppDir(dir: String)
    // RetroAchievements (runtime/achievements): [enabled, user, logged in] as "true"/"false" strings
    @JvmStatic external fun raAccount(): Array<String>
    @JvmStatic external fun raSetEnabled(on: Boolean)
    @JvmStatic external fun raLogout()
    /** Blocking (a worker thread): "" when logged in, else why not. The password isn't kept. */
    @JvmStatic external fun raLogin(user: String, password: String): String

    // ---- the game's process
    /** Runs the game on the calling thread until it ends (arguments as on the desktop). */
    @JvmStatic external fun runGame(args: Array<String>): Int
    @JvmStatic external fun surfaceChanged(surface: Surface?)
    @JvmStatic external fun surfaceDestroyed()
    /** One controller's state: buttons are input/gamepad.h's PAD bits, sticks -32768..32767, triggers 0..255. */
    @JvmStatic external fun setPad(index: Int, connected: Boolean, buttons: Int, lx: Int, ly: Int, rx: Int, ry: Int, lt: Int, rt: Int)
    /** A finger aiming the Wii Remote pointer: 0..1 across the game's surface; down = false when lifted. */
    @JvmStatic external fun setPointer(x: Float, y: Float, down: Boolean)
    /** The phone's motion as a DSU controller sends it (g, gravity's pull: X right, Y up, Z to the player; degrees/s: pitch up, yaw right, roll). */
    @JvmStatic external fun setMotion(on: Boolean, ax: Float, ay: Float, az: Float, pitch: Float, yaw: Float, roll: Float)
    /** One of the desktop hub's commands to its game (hub_link.h): pause, resume, screenshot, reload-config, reload-controllers. */
    @JvmStatic external fun gameCommand(cmd: String)
    @JvmStatic external fun gamePaused(): Boolean
    /** Whether the game's console has two screens; the app shows one at a time (gameCommand("swap-screens")). */
    @JvmStatic external fun gameHasTwoScreens(): Boolean
    /** Quit: a game of a family from a library (the Xbox 360) is stopped first (true; it saves and
     *  flushes its log); false for every other game. The app ends the process after it either way. */
    @JvmStatic external fun gameStop(): Boolean
    /** Reset in this process where the game's family can (the Xbox 360): true when done; false:
     *  the app starts the game again in a new process, as before. */
    @JvmStatic external fun gameResetInPlace(): Boolean

    // The emulated Skylanders portal / Infinity base (FiguresActivity, in the game's process;
    // figures_jni.cpp): plugged in or not, what each slot holds, and the figure files in the
    // app's folder. Figures go on and off with gameCommand("skylander-load <slot> <path>") and the like.
    // GBA (Integrated)'s files (gba_jni.cpp): the BIOS copied to the app's gba/gba_bios.bin
    // ("" done, else why not), a ROM copied to gba/roms (its path, or "!why")
    @JvmStatic external fun gbaHasBios(): Boolean
    @JvmStatic external fun gbaImportBios(source: String): String
    @JvmStatic external fun gbaImportRom(source: String, name: String): String

    @JvmStatic external fun gameIsWii(): Boolean
    @JvmStatic external fun figureEmulated(skylander: Boolean): Boolean
    @JvmStatic external fun figureSetEmulated(skylander: Boolean, on: Boolean)
    @JvmStatic external fun figureSlots(skylander: Boolean): Array<String>
    @JvmStatic external fun figureFiles(skylander: Boolean): Array<String>
    @JvmStatic external fun figureFolder(skylander: Boolean): String
    /** Frames the game has shown so far, or -1 while Show frame rate is off (the FPS counter). */
    @JvmStatic external fun gameFrames(): Int
    /** Show graphics statistics: the lines under the frame rate ("" while off). */
    @JvmStatic external fun gameStats(): String
    /** A keyboard key or mouse button (a Windows virtual-key code) down or up (Keyboard). */
    @JvmStatic external fun setKey(vk: Int, down: Boolean)
    /** The on-screen controls that fit the game's player 1: gc, wii, wii-sword, wii-sideways. */
    @JvmStatic external fun touchLayout(releaseId: String): String

    // ---- the app's screens
    /** One row per installed release (GameRow.parse). */
    @JvmStatic external fun listGames(): Array<String>
    /** Installs a disc image (blocks): "" when done, else why not ("key-<n>: …" when a key of the player's is needed: KEY_…).
     *  imagePath: "/proc/self/fd/<n>"; name: what Android calls the file (a file handed over that way has no name of its own). */
    @JvmStatic external fun installDisc(imagePath: String, name: String): String

    // ---- what the desktop hub knows about consoles (hub_jni.cpp; Hub.kt has the rows)
    @JvmStatic external fun consoles(): Array<String>
    /** From how many consoles with games on the choice of one is shown. */
    @JvmStatic external fun consoleListFrom(): Int
    /** The endings of the files the installer takes ("iso"). */
    @JvmStatic external fun gameFileEndings(): Array<String>
    /** The program's table of settings (SettingRow.parse). */
    @JvmStatic external fun settingsRows(): Array<String>
    /** The consoles' own values in the rows several consoles share (SettingsPlan.differing): "<console's id>\t<section/key>\t<value>". */
    @JvmStatic external fun sharedDifferences(): Array<String>
    /** What is in folders the player added: images "<address>\t<game ID>\t<console whose key file it needs>", games "<ID>\t<title>\t<console>\t<address>\t<1 installed>\t<1 no recipe>". */
    @JvmStatic external fun foundGames(folders: Array<String>, images: Array<String>, unknown: Array<String>, crashed: Array<String>,
                                       locked: Array<String>, games: Array<String>): Array<String>
    /** CREDITS.md's entries (its text as UTF-8). */
    @JvmStatic external fun credits(markdown: ByteArray): Array<String>
    /** What a list says about a game file that isn't installed (FileStanding.parse). */
    @JvmStatic external fun fileStatus(gameId: String): String
    /** [bytes written, bytes in all (0 while unknown)] of the install running. */
    @JvmStatic external fun installProgress(): LongArray
    /** Before the first of the games installed in a row: an older Cancel no longer counts. */
    @JvmStatic external fun installBegin()
    @JvmStatic external fun installCancel()
    // the console keys a player supplies (runtime/install/player_key.h, enum PlayerKey)
    const val KEY_WII = 0
    const val KEY_XBOX360 = 1
    const val KEY_PSP = 2   // a named key file: only as a file, never typed (PlayerKey_FileOnly)
    const val KEY_PS3 = 3   // a named key file too (ps3_plain.h); a download's licence and a disc key are asked per game
    const val KEY_VITA = 4  // the same (a game's licence file is found by the installer, not stored here)
    const val KEY_N3DS = 5  // the 3DS key file: named too (a game's seed comes from a seeddb.bin, not stored here)
    const val KEY_WIIU = 6  // a named key file too (wiiu_plain.h; a disc's own key is asked for once, not stored here)
    /** Saves one from the player's own key file: "" when done, else why not. */
    @JvmStatic external fun setKeyFile(which: Int, path: String): String
    /** Copies a game's code library built elsewhere to where the game loads it from (testing). */
    @JvmStatic external fun importGameCode(source: String, codePath: String): String
    // ---- graphics mods (GraphicsModsActivity; runtime/gx/graphics_mods.h)
    /** A release's game's graphics mods: "<source>\t<path>\t<title>\t<author>\t<description>\t<1 on>\t<unsupported>\t<1 nothing to do>" each. */
    @JvmStatic external fun graphicsMods(release: String): Array<String>
    /** Turns one on or off: false when it couldn't be saved. */
    @JvmStatic external fun setGraphicsMod(release: String, source: String, path: String, enabled: Boolean): Boolean

    // ---- the Save Manager (SaveManagerActivity)
    /** The installed GameCube/Wii games: "<game ID>\t<1 Wii, 0 GameCube>\t<title>\t<saves>" each. */
    @JvmStatic external fun saveGames(): Array<String>
    /** Saves (a GameCube save or memory card file, or a folder of saves) each into the installed game it's of: what happened. */
    @JvmStatic external fun importSave(source: String, wii: Boolean): String
    /**
     * Saves out for other programs, laid out as Dolphin's user folder, into dest (a folder in the
     * cache): one game's (gameId), or every game of the console with "" (and a memory card file
     * per region for GameCube). What happened; it starts with "!" when nothing was exported.
     */
    @JvmStatic external fun exportSaves(gameId: String, wii: Boolean, dest: String): String

    // ---- the settings screens (config.ini: the global settings, and a game's own on top)
    /** Makes the global ("") or a release's game's settings the ones in use: [config.ini text, "section/key"s the game sets itself, those it has from its console]. */
    @JvmStatic external fun settingsOpen(releaseId: String): Array<String>
    /** The same for a console's page (its id): what is set for all its games. */
    @JvmStatic external fun settingsOpenConsole(consoleId: String): Array<String>
    /** One setting, as its config.ini line, saved at once. False: it couldn't be written, and nothing changed. */
    @JvmStatic external fun settingsSet(section: String, key: String, value: String): Boolean
    /** A game's setting back to the global one. False: it couldn't be written. */
    @JvmStatic external fun settingsReset(section: String, key: String): Boolean
    /** The post-processing shaders to pick from (Dolphin's, built in, and the app's shaders folder's). */
    @JvmStatic external fun postProcessShaders(): Array<String>
    /** "<config.ini key>\t<the game's name for it>" for the 12 button bindings. */
    @JvmStatic external fun bindActions(releaseId: String): Array<String>

    // ---- a game's options and versions (read from its code library)
    /** "" when the release's options can be read, else why not (no code library yet). */
    @JvmStatic external fun gameSelect(releaseId: String): String
    /** "<index>\t<group>\t<name>\t<about>\t<credit>\t<1 if on>" each. */
    @JvmStatic external fun gameOptions(): Array<String>
    @JvmStatic external fun setGameOption(index: Int, on: Boolean)
    /** "<name>\t<about>" each, then the current version's index (-1: the player's own choice). */
    @JvmStatic external fun gamePresets(): Array<String>
    @JvmStatic external fun applyPreset(index: Int)

    // ---- a console key typed in
    /** 32 hex digits: "" when saved, else why not. */
    @JvmStatic external fun setKeyText(which: Int, text: String): String
    @JvmStatic external fun haveKey(which: Int): Boolean
    /** Whether this app takes key files at all. */
    @JvmStatic external fun takesKeys(): Boolean

    // ---- building a game's code on the phone (the build kit: scripts in filesDir, Python and
    // clang/lld in the native library folder)
    /** The kit's programs' folder and a temporary folder; sets the environment its scripts run in. */
    @JvmStatic external fun setBuildEnv(nativeDir: String, cacheDir: String)
    /** "" when the game's code can be built here, else why not. */
    @JvmStatic external fun buildAvailable(): String
    /** Starts building a release's game's code: "" or why not. */
    @JvmStatic external fun buildStart(releaseId: String): String
    /** [running, step, steps, done, total, what it is doing, finished (once), ok, message, log path]. */
    @JvmStatic external fun buildPoll(releaseId: String): Array<String>
    @JvmStatic external fun buildCancel()
    /** Build all: the installed games whose code needs building, "<release>\t<title>\t<why>" (reads files: a worker thread). */
    @JvmStatic external fun buildAllFind(): Array<String>
    /** Starts building these games one after another (BuildService follows it): "" or why not. */
    @JvmStatic external fun buildAllStart(releaseIds: Array<String>): String

    // ---- reports to the developers (sent only when the player presses Send)
    /** "<folder>\t<kind>\t<what>\t<game>\t<when>\t<files, '|' between>" each, newest first. */
    @JvmStatic external fun reportsPending(): Array<String>
    /** Sends one (blocks: a worker thread): [1 if sent, what to show]. */
    @JvmStatic external fun reportSend(dir: String, note: String): Array<String>
    @JvmStatic external fun reportDecline(dir: String)
    /** A "Report this game" folder for a release installed in dataDir, as a reportsPending row ("" if it couldn't be made). */
    @JvmStatic external fun reportMakeGame(releaseId: String, dataDir: String): String

    // ---- controller mappings (controllers_jni.cpp; ControllersActivity, MappingActivity)
    /** "<id>\t<title>\t<ports>" for GCPad, Wiimote, Classic, Hotkeys. */
    @JvmStatic external fun mapKinds(): Array<String>
    /** One port's mapping as rows: port / control / setting / column (controllers_jni.cpp). */
    @JvmStatic external fun mapGet(kind: String, port: Int): Array<String>
    @JvmStatic external fun mapSetBind(kind: String, port: Int, control: Int, text: String)
    @JvmStatic external fun mapSetUsed(kind: String, port: Int, used: Boolean)
    @JvmStatic external fun mapSetDevice(kind: String, port: Int, device: String)
    @JvmStatic external fun mapSetSetting(kind: String, port: Int, key: String, value: Int)
    @JvmStatic external fun mapDefault(kind: String, port: Int)
    @JvmStatic external fun mapClear(kind: String, port: Int)
    /** "<device>\t<as shown>" for each connected device. */
    @JvmStatic external fun mapDevices(): Array<String>
    @JvmStatic external fun mapProfiles(kind: String): Array<String>
    @JvmStatic external fun mapSaveProfile(kind: String, port: Int, name: String): Boolean
    @JvmStatic external fun mapLoadProfile(kind: String, port: Int, name: String): Boolean
    @JvmStatic external fun mapDetectStart(kind: String, port: Int, control: Int, allDevices: Boolean, add: Boolean)
    /** "" still waiting, "-" gave up, else the binding made. */
    @JvmStatic external fun mapDetectPoll(kind: String, port: Int): String
    @JvmStatic external fun mapValues(kind: String, port: Int): FloatArray
    /** The mapping screens are shown: a keyboard connected to the phone counts as a device. */
    @JvmStatic external fun mapFocus(shown: Boolean)

    // ---- mods and Gecko codes (mods_jni.cpp; ModsActivity). The list, download and install calls block.
    @JvmStatic external fun modsOpen(releaseId: String, dataDir: String): Array<String>
    @JvmStatic external fun modsSetEnabled(folder: String, on: Boolean)
    @JvmStatic external fun modsMove(folder: String, by: Int)
    @JvmStatic external fun modsRemove(folder: String): String
    @JvmStatic external fun modsInstallFile(path: String, name: String): Array<String>
    @JvmStatic external fun modsProgress(): LongArray
    /** The install that needed the game's disc image, again with it (as modsInstallFile). */
    @JvmStatic external fun modsRetry(imagePath: String): Array<String>
    @JvmStatic external fun modsRetryCancel()
    @JvmStatic external fun modsCancel()
    @JvmStatic external fun gbList(): Array<String>
    @JvmStatic external fun gbDetails(id: Long): Array<String>
    @JvmStatic external fun gbInstall(modId: Long, fileId: Long): Array<String>
    @JvmStatic external fun geckoList(): Array<String>
    @JvmStatic external fun geckoSet(index: Int, on: Boolean): String
    @JvmStatic external fun geckoDownload(): Array<String>

    // ---- updates (update_jni.cpp)
    /** Looks for a newer release through signed update files, on the caller's thread: empty in a
     *  build without update keys, ["error", why], ["none"], or ["offer", version ("v1.2.3"), title,
     *  notes, commit, size, SHA-256, address of the APK, more addresses...]. */
    @JvmStatic external fun updateCheck(manual: Boolean): Array<String>

    // ---- the game list's pictures and the game folders (app_jni.cpp)
    /** An installed game's picture: "png:<path>", "rgba:<path>" or "". */
    @JvmStatic external fun gameArt(releaseId: String, dataDir: String): String
    /** A disc image: "<game ID>\t<title>\t<1 known>\t<picture>\t<console whose key file it needs>" (DiscInfo.parse), or "" if it isn't one. */
    @JvmStatic external fun discInfo(imagePath: String, name: String): String

    /**
     * An HTTPS request for the core (platform/android/http.cpp: sending reports), on the
     * caller's thread: [status (Int, 0 if none), the answer's body (GET), why it failed or null].
     * range "first-last" or "" (GET); body: a POST's, else null; maxBytes: the most a GET keeps.
     */
    @JvmStatic
    fun httpRequest(method: String, url: String, headers: Array<String>, body: ByteArray?, maxBytes: Long,
                    range: String): Array<Any?> {
        if (!url.startsWith("https://")) return arrayOf(0, null, "only https addresses")
        var c: java.net.HttpURLConnection? = null
        return try {
            c = java.net.URL(url).openConnection() as java.net.HttpURLConnection
            c.connectTimeout = 10_000
            c.readTimeout = 60_000
            c.requestMethod = method
            c.instanceFollowRedirects = method == "GET"   // (a POST isn't repeated somewhere else)
            for (h in headers) {
                val i = h.indexOf(':')
                if (i > 0) c.setRequestProperty(h.substring(0, i).trim(), h.substring(i + 1).trim())
            }
            if (range.isNotEmpty()) c.setRequestProperty("Range", "bytes=$range")
            if (body != null) {
                c.doOutput = true
                c.setFixedLengthStreamingMode(body.size)
                c.outputStream.use { it.write(body) }
            }
            val status = c.responseCode
            if (c.url.protocol != "https") return arrayOf(status, null, "redirected away from https")
            val stream = if (status in 200..299) c.inputStream else c.errorStream
            val out = java.io.ByteArrayOutputStream()
            stream?.use { input ->
                val buf = ByteArray(1 shl 16)
                while (true) {
                    val n = input.read(buf)
                    if (n < 0) break
                    out.write(buf, 0, n)
                    if (out.size() > maxBytes) return arrayOf(status, null, "the answer is too big")
                }
            }
            arrayOf(status, out.toByteArray(), null)   // (a POST's answer too: RetroAchievements' server calls read it)
        } catch (e: Exception) {
            arrayOf(0, null, "cannot reach ${url.substringAfter("://").substringBefore('/')} (${e.message ?: e.javaClass.simpleName})")
        } finally {
            c?.disconnect()
        }
    }

    /**
     * A GET for the core whose answer goes into a file instead of memory (platform/android/http.cpp
     * Http_Fetch: downloads of mods, texture packs and game lists, which can be hundreds of MB),
     * 64 KB at a time, on the caller's thread: [status (Int, 0 if none), why it failed or null].
     * After each piece it tells the core how far it got (httpProgress, with the core's progress
     * pointer, 0 for none), which answers false when the player cancelled. range "first-last" or
     * "", maxBytes: the most it keeps.
     */
    @JvmStatic
    fun httpToFile(url: String, headers: Array<String>, maxBytes: Long, range: String, path: String,
                   progress: Long): Array<Any?> {
        if (!url.startsWith("https://")) return arrayOf(0, "only https addresses")
        var c: java.net.HttpURLConnection? = null
        return try {
            c = java.net.URL(url).openConnection() as java.net.HttpURLConnection
            c.connectTimeout = 10_000
            c.readTimeout = 60_000
            for (h in headers) {
                val i = h.indexOf(':')
                if (i > 0) c.setRequestProperty(h.substring(0, i).trim(), h.substring(i + 1).trim())
            }
            if (range.isNotEmpty()) c.setRequestProperty("Range", "bytes=$range")
            val status = c.responseCode
            if (c.url.protocol != "https") return arrayOf(status, "redirected away from https")
            if (status !in 200..299) return arrayOf(status, null)   // (the core says what the status means)
            val total = c.contentLengthLong   // (-1: the server didn't say)
            var done = 0L
            c.inputStream.use { input ->
                java.io.File(path).outputStream().use { out ->
                    val buf = ByteArray(1 shl 16)
                    while (true) {
                        val n = input.read(buf)
                        if (n < 0) break
                        out.write(buf, 0, n)
                        done += n
                        if (done > maxBytes) return arrayOf(status, "the answer is too big")
                        if (!httpProgress(progress, done, total)) return arrayOf(status, "cancelled")
                    }
                }
            }
            arrayOf(status, null)
        } catch (e: Exception) {
            arrayOf(0, "cannot reach ${url.substringAfter("://").substringBefore('/')} (${e.message ?: e.javaClass.simpleName})")
        } finally {
            c?.disconnect()
        }
    }
    /** How far httpToFile got (the core's HttpProgress; 0: none): false when it was cancelled. */
    @JvmStatic external fun httpProgress(progress: Long, done: Long, total: Long): Boolean

    // ---- USB HID devices for the core (platform/android/hid.cpp; UsbHid): DolphinBar, GameCube adapter
    @JvmStatic fun usbList(vendor: Int, product: Int): Array<String> = UsbHid.list(vendor, product)
    @JvmStatic fun usbOpen(path: String): Int = UsbHid.open(path)
    @JvmStatic fun usbClose(handle: Int) = UsbHid.close(handle)
    @JvmStatic fun usbRead(handle: Int, buf: ByteArray, timeoutMs: Int): Int = UsbHid.read(handle, buf, timeoutMs)
    @JvmStatic fun usbWrite(handle: Int, buf: ByteArray, len: Int): Boolean = UsbHid.write(handle, buf, len)

    /** The core's rumble for a controller (input.cpp Pad_SetRumble; 0..65535, 0: off). */
    @JvmStatic fun padRumble(index: Int, strength: Int) {
        GamepadInput.active?.let { pads -> messageActivity?.runOnUiThread { pads.rumble(index, strength) } }
    }

    /** A PNG the core writes (screenshots): ARGB pixels, Android's encoder. */
    @JvmStatic
    fun savePng(path: String, width: Int, height: Int, argb: IntArray): Boolean = try {
        val bmp = android.graphics.Bitmap.createBitmap(argb, width, height, android.graphics.Bitmap.Config.ARGB_8888)
        java.io.File(path).outputStream().use { bmp.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, it) }
    } catch (e: Exception) {
        false
    }

    /** The game's process's context, for its screenshots (GameActivity sets it). */
    @Volatile var gameContext: android.content.Context? = null

    /**
     * A screenshot the game saved (Take screenshot; called on the game's render thread): copied
     * into the phone's pictures (Pictures/RecompArch), where the gallery shows it.
     */
    @JvmStatic
    fun screenshotSaved(path: String) {
        val context = gameContext ?: return
        val file = java.io.File(path)
        val ok = try {
            val values = android.content.ContentValues().apply {
                put(android.provider.MediaStore.Images.Media.DISPLAY_NAME, file.name)
                put(android.provider.MediaStore.Images.Media.MIME_TYPE, "image/png")
                put(android.provider.MediaStore.Images.Media.RELATIVE_PATH, "Pictures/RecompArch")
            }
            val resolver = context.contentResolver
            val uri = resolver.insert(android.provider.MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)
            uri != null && (resolver.openOutputStream(uri)?.use { out -> file.inputStream().use { it.copyTo(out) }; true } ?: false)
        } catch (e: Exception) {
            false
        }
        (messageActivity ?: return).runOnUiThread {
            android.widget.Toast.makeText(context, if (ok) R.string.screenshot_saved else R.string.screenshot_failed,
                android.widget.Toast.LENGTH_SHORT).show()
        }
    }

    /**
     * A notice from the game (runtime/notices.h: RetroAchievements unlocks, why achievements
     * are off, ...), shown as a toast over the game. Called on the game's threads.
     */
    @JvmStatic
    fun notice(title: String, text: String) {
        val activity = messageActivity ?: return
        activity.runOnUiThread {
            android.widget.Toast.makeText(activity, "$title\n$text", android.widget.Toast.LENGTH_LONG).show()
        }
    }

    /** The activity a message from the game is shown over (GameActivity sets it). */
    @Volatile var messageActivity: Activity? = null

    /**
     * A message box from the game (called on the game's thread; it waits for the answer).
     * buttons: 0 OK, 1 OK/Cancel, 2 Yes/No/Cancel. Answers MsgResult: 0 OK, 1 Cancel, 2 Yes, 3 No.
     */
    @JvmStatic
    fun showMessage(title: String, text: String, buttons: Int, icon: Int): Int {
        val activity = messageActivity ?: return if (buttons == 0) 0 else 1
        var answer = if (buttons == 0) 0 else 1
        val done = CountDownLatch(1)
        activity.runOnUiThread {
            val b = MaterialAlertDialogBuilder(activity).setTitle(title).setMessage(text).setCancelable(false)
            when (buttons) {
                0 -> b.setPositiveButton(android.R.string.ok) { _, _ -> answer = 0 }
                1 -> b.setPositiveButton(android.R.string.ok) { _, _ -> answer = 0 }
                    .setNegativeButton(android.R.string.cancel) { _, _ -> answer = 1 }
                else -> b.setPositiveButton(R.string.yes) { _, _ -> answer = 2 }
                    .setNegativeButton(R.string.no) { _, _ -> answer = 3 }
                    .setNeutralButton(android.R.string.cancel) { _, _ -> answer = 1 }
            }
            b.setOnDismissListener { done.countDown() }
            if (activity.isFinishing) done.countDown() else b.show()
        }
        done.await(1, TimeUnit.HOURS)
        return answer
    }
}
