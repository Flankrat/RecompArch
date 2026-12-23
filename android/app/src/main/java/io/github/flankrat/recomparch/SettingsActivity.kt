// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.content.Intent
import android.os.Bundle
import android.provider.OpenableColumns
import androidx.activity.result.contract.ActivityResultContracts
import android.widget.FrameLayout
import android.widget.LinearLayout
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.preference.ListPreference
import androidx.preference.Preference
import androidx.preference.PreferenceCategory
import androidx.preference.PreferenceDataStore
import androidx.preference.PreferenceFragmentCompat
import androidx.preference.PreferenceScreen
import androidx.preference.SwitchPreferenceCompat
import com.google.android.material.dialog.MaterialAlertDialogBuilder

/**
 * Settings, in the desktop hub's three layers: the global ones, a console's page (EXTRA_CONSOLE), which
 * is the global ones with what is set for every game of it on top, and a game's (EXTRA_RELEASE), which is
 * its console's with that game's own changes on top, like Dolphin's per-game settings. Each shows the
 * rows that apply (Hub.kt SettingsRows); one that is set here is marked and can be put back (touch and
 * hold, or hold A), the menu puts them all back. A game's screen also has its version and options (its
 * build's patches, from its code library).
 * Everything is saved at once in config.ini; a game reads it when it starts.
 */
class SettingsActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_RELEASE = "release"   // a release ID: that game's settings; none: the global ones
        const val EXTRA_TITLE = "title"
        const val EXTRA_DATA = "data"         // the release's data folder (Report this game)
        const val EXTRA_CONSOLE = "console"   // a console's id: its page; with EXTRA_RELEASE: that game's console

        fun intent(context: Context, release: String? = null, title: String? = null) =
            Intent(context, SettingsActivity::class.java).putExtra(EXTRA_RELEASE, release).putExtra(EXTRA_TITLE, title)

        /** A console's page. */
        fun console(context: Context, c: ConsoleRow) = Intent(context, SettingsActivity::class.java).putExtra(EXTRA_CONSOLE, c.id)
            .putExtra(EXTRA_TITLE, context.getString(R.string.console_settings_of, c.name))
    }

    private lateinit var keys: PlayerKeys

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        val release = intent.getStringExtra(EXTRA_RELEASE)
        val console = intent.getStringExtra(EXTRA_CONSOLE)
        keys = PlayerKeys(this) { (supportFragmentManager.findFragmentById(R.id.settings_frame) as? SettingsFragment)?.build() }
        val toolbar = screen(intent.getStringExtra(EXTRA_TITLE) ?: getString(R.string.settings), FrameLayout(this).apply { id = R.id.settings_frame })
        toolbar.subtitle = if (release != null) getString(R.string.game_settings_note)
            else HubData.console(console ?: "")?.let { getString(R.string.console_settings_note, it.name) }
        val fragment = if (savedInstanceState == null) SettingsFragment().also {
            it.arguments = Bundle().apply { putString(EXTRA_RELEASE, release); putString(EXTRA_CONSOLE, console) }
            supportFragmentManager.beginTransaction().replace(R.id.settings_frame, it).commit()
        } else supportFragmentManager.findFragmentById(R.id.settings_frame) as SettingsFragment
        if (release != null) toolbar.menu.add(R.string.report_game).setOnMenuItemClickListener {
            Reports.reportGame(this, release, intent.getStringExtra(EXTRA_DATA) ?: "")
            true
        }
        if (release != null || console != null) toolbar.menu.add(R.string.reset_page).setOnMenuItemClickListener {
            (supportFragmentManager.findFragmentById(R.id.settings_frame) as? SettingsFragment ?: fragment).resetAll()
            true
        }
    }

    class SettingsFragment : PreferenceFragmentCompat() {
        private var release: String? = null
        private var console = ""   // the page's console, or the game's ("": the global page, or not known)
        private val page get() = if (release != null) SettingsRows.Page.GAME
            else if (console.isNotEmpty()) SettingsRows.Page.CONSOLE else SettingsRows.Page.GLOBAL
        private fun shows(key: String) = SettingsRows.on(key, page, console)

        // GBA (Integrated): the file being picked (0 the BIOS, 1-4 that port's cartridge). Android
        // hands over a descriptor, so the core copies the file into the app's gba folder
        // (gba_jni.cpp); a cartridge's copy is then saved as config.ini [GBA] romN.
        private var gbaPick = -1
        private val pickGba = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            val which = gbaPick
            if (uri == null || which < 0) return@registerForActivityResult
            val ctx = requireContext()
            var name = "cartridge.gba"
            ctx.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
                if (it.moveToFirst() && !it.isNull(0)) name = it.getString(0)
            }
            val result = ctx.contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                val fd = "/proc/self/fd/${pfd.fd}"
                if (which == 0) NativeLibrary.gbaImportBios(fd)
                else NativeLibrary.gbaImportRom(fd, name).let { path ->
                    if (path.startsWith("!")) path.substring(1)
                    else { put("gba/rom$which", path); "" }
                }
            } ?: getString(R.string.gba_read_failed)
            if (result.isNotEmpty())
                MaterialAlertDialogBuilder(ctx).setTitle(R.string.gba_integrated).setMessage(result)
                    .setPositiveButton(android.R.string.ok, null).show()
            load()
            build()
        }
        private val values = HashMap<String, String>()   // "section/key" -> config.ini value
        private val own = HashSet<String>()              // set on this page (for this game, for this console)
        private val fromConsole = HashSet<String>()      // a game's page: set for every game of its console (it has that unless it sets its own)
        private val plainSummary = HashMap<String, CharSequence?>()

        /** Settings read and written as config.ini lines through the core. */
        private inner class Store : PreferenceDataStore() {
            override fun getString(key: String, defValue: String?) = values[key] ?: defValue
            override fun getBoolean(key: String, defValue: Boolean) = values[key]?.let { isOn(it) } ?: defValue
            override fun putString(key: String, value: String?) = put(key, value ?: "")
            override fun putBoolean(key: String, value: Boolean) = put(key, if (value) "true" else "false")
        }

        // (config.ini has true / false, a console family's rows 1 / 0)
        private fun isOn(value: String?) = value == "true" || value == "1"

        private fun put(key: String, value: String) {
            val (section, name) = key.split('/', limit = 2)
            load()   // (this page's settings in use, whatever another screen had opened meanwhile)
            NativeLibrary.settingsSet(section, name, value)
            load()
            markOwn()
        }

        /** One of this page's own settings back to the layer below it. */
        private fun reset(key: String) {
            val (section, name) = key.split('/', limit = 2)
            NativeLibrary.settingsReset(section, name)
        }

        /** The settings in use, from the core: their values, and which the game sets itself. */
        private fun load() {
            val r = if (page == SettingsRows.Page.CONSOLE) NativeLibrary.settingsOpenConsole(console) else NativeLibrary.settingsOpen(release ?: "")
            values.clear()
            var section = ""
            for (line in r[0].lines()) {
                when {
                    line.isEmpty() || line.startsWith(";") -> {}
                    line.startsWith("[") -> section = line.substring(1, line.indexOf(']')).lowercase()
                    " = " in line -> values["$section/" + line.substringBefore(" = ")] = line.substringAfter(" = ")
                }
            }
            own.clear()
            own.addAll(r[1].lines().filter { it.isNotEmpty() })
            fromConsole.clear()
            fromConsole.addAll(r[2].lines().filter { it.isNotEmpty() })
        }

        fun resetAll() {
            load()
            for (key in own.toList()) reset(key)
            load()
            build()
        }

        override fun onCreatePreferences(savedInstanceState: Bundle?, rootKey: String?) {
            release = arguments?.getString(EXTRA_RELEASE)
            console = arguments?.getString(EXTRA_CONSOLE) ?: release?.let { r ->
                // (opened from the running game: which console it is, the list knows)
                HubData.games?.firstOrNull { it.id == r }?.standing?.consoleId
            } ?: ""
            preferenceManager.preferenceDataStore = Store()
            load()
            build()
        }

        fun build() {
            val ctx = preferenceManager.context
            val screen = preferenceManager.createPreferenceScreen(ctx)
            preferenceScreen = screen
            plainSummary.clear()
            release?.let { gameSection(screen, it) }
            when (page) {
                SettingsRows.Page.GLOBAL -> consolesLink(screen)
                SettingsRows.Page.CONSOLE -> HubData.console(console)?.let { consoleFacts(screen, it) }
                else -> {}
            }
            // the console's own rows, from its family's table (an Xbox 360 or Xbox game: family.h)
            val family = if (page == SettingsRows.Page.GLOBAL) emptyList() else NativeLibrary.familyRows(console).mapNotNull { FamilyRow.parse(it) }

            val video = category(screen, R.string.cat_graphics)
            list(video, "video/internal_scale", R.string.internal_scale,
                arrayOf("1× (640×528)", "2× (1280×1056)", "3× (1920×1584)", "4× (2560×2112)", "5× (3200×2640)", "6× (3840×3168)"),
                arrayOf("1", "2", "3", "4", "5", "6"))
            list(video, "video/frame_rate", R.string.frame_rate,
                arrayOf(getString(R.string.frame_rate_original), getString(R.string.frame_rate_60)), arrayOf("30", "60"))
            list(video, "video/aspect_ratio", R.string.aspect_ratio,
                arrayOf(getString(R.string.aspect_auto), "16:9", "4:3", getString(R.string.aspect_stretch)),
                arrayOf("auto", "16:9", "4:3", "stretch"))
            val xboxScales = arrayOf("1", "2", "3")
            list(video, "video/xbox_scale", R.string.internal_scale, xboxScales.map { "$it×" }.toTypedArray(), xboxScales)
            familyRows(video, family, "graphics")
            switch(video, "video/widescreen", R.string.widescreen, R.string.widescreen_about)
            switch(video, "video/widescreen_hack", R.string.widescreen_hack, R.string.widescreen_hack_about)
            list(video, "video/anisotropy", R.string.anisotropy,
                arrayOf(getString(R.string.anisotropy_game), "2×", "4×", "8×", "16×"), arrayOf("1", "2", "4", "8", "16"))
            list(video, "video/texture_filtering", R.string.texture_filtering,
                arrayOf(getString(R.string.texture_filtering_default), getString(R.string.texture_filtering_nearest),
                    getString(R.string.texture_filtering_linear)),
                arrayOf("default", "nearest", "linear"))
            switch(video, "video/disable_fog", R.string.disable_fog, R.string.disable_fog_about)
            // anti-aliasing (Dolphin's MSAA / SSAA; read when the game starts)
            list(video, "video/msaa", R.string.anti_aliasing,
                arrayOf(getString(R.string.off), "2×", "4×", "8×"), arrayOf("1", "2", "4", "8"))
            switch(video, "video/ssaa", R.string.ssaa, R.string.ssaa_about)
            // lighting per pixel (Dolphin's Per-Pixel Lighting; read when the game starts)
            switch(video, "video/per_pixel_lighting", R.string.per_pixel_lighting, R.string.per_pixel_lighting_about)
            // hand-drawn mipmaps keep their 1x distance (Dolphin's Arbitrary Mipmap Detection)
            list(video, "video/arbitrary_mipmap_detection", R.string.arbitrary_mipmaps,
                arrayOf(getString(R.string.auto_dolphin), getString(R.string.on), getString(R.string.off)),
                arrayOf("auto", "on", "off"))
            // EFB copies at the internal resolution or the console's (Dolphin's Scaled EFB Copy)
            list(video, "video/scaled_efb_copies", R.string.scaled_efb_copies,
                arrayOf(getString(R.string.auto_dolphin), getString(R.string.on), getString(R.string.scaled_efb_copies_off)),
                arrayOf("auto", "on", "off"))
            switch(video, "video/vsync", R.string.vsync, R.string.vsync_about)
            switch(video, "video/show_fps", R.string.show_fps, 0)
            switch(video, "video/show_graphics_stats", R.string.show_graphics_stats, R.string.show_graphics_stats_about)
            switch(video, "video/gpu_thread", R.string.gpu_thread, R.string.gpu_thread_about)
            list(video, "video/shader_mode", R.string.shader_mode,
                arrayOf(getString(R.string.shader_specialized), getString(R.string.shader_skip), getString(R.string.shader_hybrid),
                    getString(R.string.shader_uber)),
                arrayOf("specialized", "skip", "hybrid", "ubershaders"))
            // EFB copies also written to RAM (config.ini efb_copies; Dolphin's Store EFB Copies to Texture Only)
            list(video, "video/efb_copies", R.string.efb_copies,
                arrayOf(getString(R.string.efb_copies_auto), getString(R.string.efb_copies_ram), getString(R.string.efb_copies_gpu)),
                arrayOf("auto", "ram", "gpu"))
            // a post-processing shader over the picture (Dolphin's Post-Processing Effect: its shaders,
            // built in, and any in the app's shaders folder; their options come from postprocess.ini)
            val shaders = NativeLibrary.postProcessShaders()
            list(video, "video/post_processing_shader", R.string.post_processing,
                arrayOf(getString(R.string.off)) + shaders, arrayOf("") + shaders)
            // colour correction (Dolphin's Color Correction): the game's TV colours and gamma to the screen's
            // stereoscopic 3D (Dolphin's Stereoscopy; anaglyph / passive use Dolphin's shaders of that kind)
            list(video, "video/stereo_mode", R.string.stereo_mode,
                arrayOf(getString(R.string.off), getString(R.string.stereo_sbs), getString(R.string.stereo_tab),
                    getString(R.string.stereo_anaglyph), getString(R.string.stereo_passive)),
                arrayOf("off", "side-by-side", "top-and-bottom", "anaglyph", "passive"))
            val depths = arrayOf("5", "10", "15", "20", "25", "30", "40", "50", "60", "80", "100")
            list(video, "video/stereo_depth", R.string.stereo_depth, depths.map { "$it%" }.toTypedArray(), depths)
            val convergences = arrayOf("0", "5", "10", "20", "30", "50", "75", "100", "150", "200", "300", "500", "1000")
            list(video, "video/stereo_convergence", R.string.stereo_convergence, convergences, convergences)
            switch(video, "video/stereo_swap_eyes", R.string.stereo_swap_eyes, R.string.stereo_swap_eyes_about)
            switch(video, "video/correct_color_space", R.string.correct_color_space, R.string.correct_color_space_about)
            list(video, "video/game_color_space", R.string.game_color_space,
                arrayOf(getString(R.string.color_space_ntscm), getString(R.string.color_space_ntscj), getString(R.string.color_space_pal)),
                arrayOf("ntsc-m", "ntsc-j", "pal"))
            switch(video, "video/correct_gamma", R.string.correct_gamma, R.string.correct_gamma_about)
            // (written as config.ini writes them, so the one in use is found)
            val gammas = arrayOf("2.2", "2.25", "2.3", "2.35", "2.4", "2.45", "2.5", "2.55", "2.6", "2.65", "2.7", "2.75", "2.8")
            list(video, "video/game_gamma", R.string.game_gamma, gammas, gammas)
            switch(video, "video/sdr_display_gamma_srgb", R.string.sdr_gamma_srgb, R.string.sdr_gamma_srgb_about)
            list(video, "video/sdr_display_custom_gamma", R.string.sdr_custom_gamma, gammas, gammas)
            switch(video, "video/texture_pack", R.string.texture_pack, R.string.texture_pack_about)
            // Dolphin's graphics mods: on or off here, which ones in the game's own list (GraphicsModsActivity)
            switch(video, "video/graphics_mods", R.string.graphics_mods, R.string.graphics_mods_about)
            if (shows("video/graphics_mods")) release?.let { rel ->
                video.addPreference(Preference(ctx).apply {
                    title = getString(R.string.graphics_mods_pick)
                    summary = getString(R.string.graphics_mods_pick_about)
                    isIconSpaceReserved = false
                    setOnPreferenceClickListener { startActivity(GraphicsModsActivity.intent(requireContext(), rel)); true }
                })
            }
            // every texture written as a PNG, as texture packs name them (Dolphin's Dump Textures)
            switch(video, "system/dump_textures", R.string.dump_textures, R.string.dump_textures_about)

            val system = category(screen, R.string.cat_system)
            list(system, "system/language", R.string.language,
                resources.getStringArray(R.array.languages),
                arrayOf("english", "german", "french", "spanish", "italian", "dutch", "japanese"))
            // Dolphin's Emulation Speed and Volume
            val speeds = arrayOf("25", "50", "75", "100", "150", "200", "300", "500", "1000")
            list(system, "system/emulation_speed", R.string.emulation_speed, speeds.map { "$it%" }.toTypedArray(), speeds)
            list(system, "system/volume", R.string.volume,
                arrayOf(getString(R.string.off), "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%"),
                arrayOf("0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100"))
            familyRows(system, family, "audio")
            familyRows(system, family, "system")
            switch(system, "system/check_updates", R.string.check_updates, R.string.check_updates_about)
            // the experimental fully native mode (config.h fullyNative)
            switch(system, "system/fully_native", R.string.fully_native, R.string.fully_native_about)
            // a GameCube game's memory card slots (Dolphin's Slot A / Slot B; hw/exi.cpp): picking the
            // microphone asks for the app's permission to record, which it needs to hear the phone's
            val slotNames = arrayOf(getString(R.string.slot_nothing), getString(R.string.slot_memory_card), getString(R.string.slot_microphone))
            val slotValues = arrayOf("nothing", "memory-card", "microphone")
            for ((key, title) in listOf("system/gc_slot_a" to R.string.gc_slot_a, "system/gc_slot_b" to R.string.gc_slot_b)) {
                list(system, key, title, slotNames, slotValues).setOnPreferenceChangeListener { _, value ->
                    if (value == "microphone" && ContextCompat.checkSelfPermission(requireContext(), Manifest.permission.RECORD_AUDIO)
                        != PackageManager.PERMISSION_GRANTED)
                        requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), 1)
                    true
                }
            }

            // Wii USB devices (Dolphin's Emulated USB Devices; runtime/ios/usb/): the Skylanders
            // portal and Infinity base (their figures are put on from the game menu), and the
            // USB microphones, which record from the phone's microphone (each with mute and volume)
            val usb = category(screen, R.string.cat_usb)
            switch(usb, "system/emulate_skylander_portal", R.string.emulate_skylander_portal, R.string.emulate_skylander_portal_about)
            switch(usb, "system/emulate_infinity_base", R.string.emulate_infinity_base, R.string.emulate_infinity_base_about)
            val volumes = (-50..50 step 5).map { it.toString() }.toTypedArray()
            val volumeNames = volumes.map { if (it.startsWith("-") || it == "0") "$it dB" else "+$it dB" }.toTypedArray()
            val mics = listOf(Triple("wii_speak", getString(R.string.emulate_wii_speak), getString(R.string.emulate_wii_speak_about))) +
                (1..4).map { Triple("logitech_mic$it", getString(R.string.emulate_logitech_mic_n, it), getString(R.string.emulate_logitech_mic_about)) }
            for ((name, title, about) in mics) {
                // (the config.ini keys: emulate_wii_speak / wii_speak_muted / wii_speak_volume, and
                // emulate_logitech_micN / logitech_micN_muted / logitech_micN_volume)
                val on = switch(usb, "system/emulate_$name", title, about)
                on.setOnPreferenceChangeListener { _, value ->
                    // (it records from the phone's microphone, which needs the app's permission)
                    if (value == true && ContextCompat.checkSelfPermission(requireContext(), Manifest.permission.RECORD_AUDIO)
                        != PackageManager.PERMISSION_GRANTED)
                        requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), 1)
                    true
                }
                switch(usb, "system/${name}_muted", getString(R.string.mic_muted, title), null).dependency = on.key
                list(usb, "system/${name}_volume", getString(R.string.mic_volume, title), volumeNames, volumes).dependency = on.key
            }

            val input = category(screen, R.string.cat_controls)
            if (page == SettingsRows.Page.GLOBAL) input.addPreference(ListPreference(ctx).also {
                // (the app's own setting, not config.ini's)
                it.preferenceDataStore = AppSettings.Store(ctx)
                it.key = AppSettings.TOUCH_CONTROLS
                it.title = getString(R.string.touch_controls)
                it.dialogTitle = it.title
                it.entries = arrayOf(getString(R.string.touch_auto), getString(R.string.touch_always), getString(R.string.touch_off))
                it.entryValues = arrayOf("auto", "always", "off")
                it.setDefaultValue("auto")
                it.isIconSpaceReserved = false
                it.summaryProvider = ListPreference.SimpleSummaryProvider.getInstance()
            })
            input.addPreference(Preference(ctx).apply {
                title = getString(R.string.controllers)
                summary = getString(R.string.controllers_about)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { startActivity(ControllersActivity.intent(ctx)); true }
            })
            familyRows(input, family, "controllers")
            switch(input, "input/rumble", R.string.rumble, 0)
            val strengths = (10..100 step 10).map { "$it" }.toTypedArray()
            list(input, "input/rumble_strength", R.string.rumble_strength, strengths.map { "$it%" }.toTypedArray(), strengths).dependency = "input/rumble"
            switch(input, "input/remote_speaker", R.string.remote_speaker, R.string.remote_speaker_about)
            // each player's GameCube port and, apart as in Dolphin, Wii Remote (config.ini
            // controllerN / wiimoteN): GameCube games have no Wii Remotes
            val types = arrayOf(getString(R.string.ctl_auto), getString(R.string.ctl_gamecube),
                getString(R.string.ctl_gc_adapter), getString(R.string.ctl_gba), getString(R.string.ctl_gba_emu), getString(R.string.ctl_none))
            for (i in 1..4) list(input, "input/controller$i", getString(R.string.player_n_gc, i), types,
                arrayOf("auto", "gamecube", "gc_adapter", "gba", "gba_emu", "none"))
            val remotes = arrayOf(getString(R.string.ctl_auto), getString(R.string.ctl_wiiremote),
                getString(R.string.ctl_realwiiremote), getString(R.string.ctl_none))
            for (i in 1..4) list(input, "input/wiimote$i", getString(R.string.player_n_wiimote, i), remotes,
                arrayOf("auto", "wiiremote", "realwiiremote", "none"))
            // GBA (Integrated), Dolphin's: the BIOS (needed; it's the player's own, the app ships
            // none) and each port's cartridge (none: the GBA boots to its BIOS). Its buttons are
            // mapped under Controllers.
            if (shows("gba/bios")) input.addPreference(Preference(ctx).apply {
                title = getString(R.string.gba_bios)
                summary = getString(if (NativeLibrary.gbaHasBios()) R.string.gba_bios_set else R.string.gba_bios_missing)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { gbaPick = 0; pickGba.launch(arrayOf("*/*")); true }
            })
            if (shows("gba/rom1")) for (i in 1..4) {
                val rom = values["gba/rom$i"] ?: ""
                input.addPreference(Preference(ctx).apply {
                    title = getString(R.string.gba_rom_n, i)
                    summary = if (rom.isEmpty()) getString(R.string.gba_no_cartridge) else rom.substringAfterLast('/')
                    isIconSpaceReserved = false
                    setOnPreferenceClickListener {
                        if (rom.isEmpty()) { gbaPick = i; pickGba.launch(arrayOf("*/*")) }
                        else MaterialAlertDialogBuilder(ctx).setTitle(title)
                            .setItems(arrayOf(getString(R.string.gba_choose), getString(R.string.gba_remove))) { _, which ->
                                if (which == 0) { gbaPick = i; pickGba.launch(arrayOf("*/*")) }
                                else { put("gba/rom$i", ""); build() }
                            }.show()
                        true
                    }
                })
            }
            // a game's own controller profiles (Controllers: saved profiles), as the desktop
            // game Properties' profile boxes
            if (release != null) {
                val none = getString(R.string.profile_port_mapping)
                val gc = NativeLibrary.mapProfiles("GCPad")
                val wii = NativeLibrary.mapProfiles("Wiimote")
                if (gc.isNotEmpty()) for (i in 1..4) list(input, "input/gcpad_profile$i", getString(R.string.gc_profile_n, i),
                    arrayOf(none) + gc, arrayOf("") + gc)
                if (wii.isNotEmpty()) for (i in 1..4) list(input, "input/wiimote_profile$i", getString(R.string.wii_profile_n, i),
                    arrayOf(none) + wii, arrayOf("") + wii)
                // a Kinect game's body (config.ini body_input; runtime/motion, batch 14): Controller
                // by default, or the phone's camera. Only a game's own settings offer the camera
                // (off by default, per game), and the CAMERA permission is asked for only when
                // Webcam is picked here, never before; the pose models are copied out of the APK
                // then too (PoseModels).
                list(input, "input/body_input", R.string.body_input,
                    arrayOf(getString(R.string.body_input_controller), getString(R.string.body_input_webcam)),
                    arrayOf("controller", "webcam")).setOnPreferenceChangeListener { _, value ->
                    if (value == "webcam") {
                        val app = requireContext().applicationContext
                        Thread { PoseModels.ensure(app) }.start()   // (17 MB: not on the screen's thread)
                        if (ContextCompat.checkSelfPermission(requireContext(), Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED)
                            requestPermissions(arrayOf(Manifest.permission.CAMERA), 2)
                    }
                    true
                }
                switch(input, "input/camera_mirror", R.string.camera_mirror, R.string.camera_mirror_about)
            }
            // DSU (cemuhook) motion servers: phone apps and PC tools that send a controller's motion
            switch(input, "input/dsu_enabled", R.string.dsu, R.string.dsu_about)
            if (shows("input/dsu_servers")) input.addPreference(androidx.preference.EditTextPreference(ctx).also {
                it.key = "input/dsu_servers"
                it.title = getString(R.string.dsu_servers)
                it.dialogTitle = it.title
                it.isIconSpaceReserved = false
                it.summaryProvider = androidx.preference.EditTextPreference.SimpleSummaryProvider.getInstance()
            })

            if (page == SettingsRows.Page.GLOBAL) achievements(screen)

            val binds = category(screen, R.string.cat_buttons)
            val buttons = arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "BACK", "LS", "RS", "UP", "DOWN", "LEFT", "RIGHT", "NONE")
            for (row in NativeLibrary.bindActions(release ?: "")) {
                val (key, name) = row.split('\t', limit = 2)
                // (no game says what a button does there: its key in words)
                val label = if (name == key) key.replace('_', ' ').replaceFirstChar { it.uppercase() } else name
                list(binds, "input/$key", label, buttons, buttons)
            }
            // (a group none of whose rows belong here)
            for (i in screen.preferenceCount - 1 downTo 0)
                (screen.getPreference(i) as? PreferenceCategory)?.let { if (it.preferenceCount == 0) screen.removePreference(it) }
            note(screen, getString(R.string.settings_apply_note) +
                if (page == SettingsRows.Page.GLOBAL) "" else "\n" + getString(R.string.settings_put_back_note))
            markOwn()
        }

        private fun note(group: androidx.preference.PreferenceGroup, text: String) =
            group.addPreference(Preference(preferenceManager.context).apply {
                summary = text
                isSelectable = false
                isIconSpaceReserved = false
            })

        /** The global page: where the consoles' own settings are. */
        private fun consolesLink(screen: PreferenceScreen) {
            screen.addPreference(Preference(preferenceManager.context).apply {
                title = getString(R.string.consoles)
                summary = getString(R.string.consoles_about, HubData.consoles.joinToString(", ") { it.name })
                isIconSpaceReserved = false
                setOnPreferenceClickListener { startActivity(ConsolesActivity.intent(requireContext())); true }
            })
        }

        /** A console's page: its games, what it installs from, the key file it may need. */
        private fun consoleFacts(screen: PreferenceScreen, c: ConsoleRow) {
            val ctx = preferenceManager.context
            note(screen, getString(R.string.console_about, HubData.gamesText(ctx, c), c.files))
            load()   // (counting the games put their settings in use)
            if (c.key >= 0) screen.addPreference(Preference(ctx).apply {
                title = c.keyName
                summary = getString(if (NativeLibrary.haveKey(c.key)) R.string.key_in_place else R.string.key_missing, c.keyName)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { (activity as? SettingsActivity)?.keys?.ask(c.key); true }
            })
        }

        /** The rows of the console's family that go on that page of the desktop's settings (family.h RaSetting). */
        private fun familyRows(cat: PreferenceCategory, rows: List<FamilyRow>, page: String) {
            for (r in rows) if (r.page == page) when (r.kind) {
                "bool" -> cat.addPreference(SwitchPreferenceCompat(preferenceManager.context).also {
                    it.key = r.key; it.title = r.label; it.summary = r.help
                    plainSummary[r.key] = r.help
                    it.isIconSpaceReserved = false
                })
                "choice" -> add(cat, r.key, r.label, r.choices.map { it.second }.toTypedArray(), r.choices.map { it.first }.toTypedArray())
                else -> cat.addPreference(androidx.preference.EditTextPreference(preferenceManager.context).also {
                    it.key = r.key
                    it.title = r.label
                    it.dialogTitle = r.label
                    it.dialogMessage = r.help
                    it.isIconSpaceReserved = false
                    if (r.kind != "text") it.setOnBindEditTextListener { e ->
                        e.inputType = android.text.InputType.TYPE_CLASS_NUMBER or android.text.InputType.TYPE_NUMBER_FLAG_SIGNED or
                            if (r.kind == "float") android.text.InputType.TYPE_NUMBER_FLAG_DECIMAL else 0
                    }
                    it.summaryProvider = androidx.preference.EditTextPreference.SimpleSummaryProvider.getInstance()
                })
            }
        }

        // ---- RetroAchievements: the account games log in with (not config.ini: the core keeps it,
        // runtime/achievements/achievements.h)

        private fun achievements(screen: PreferenceScreen) {
            val ctx = preferenceManager.context
            val cat = category(screen, R.string.cat_achievements)
            val account = NativeLibrary.raAccount()
            val enabled = account[0] == "true"
            val loggedIn = account[2] == "true"
            cat.addPreference(SwitchPreferenceCompat(ctx).apply {
                isPersistent = false
                title = getString(R.string.ra_enable)
                summary = getString(R.string.ra_about)
                isChecked = enabled
                isIconSpaceReserved = false
                setOnPreferenceChangeListener { _, v -> NativeLibrary.raSetEnabled(v as Boolean); build(); true }
            })
            cat.addPreference(Preference(ctx).apply {
                isIconSpaceReserved = false
                isEnabled = enabled
                title = if (loggedIn) getString(R.string.ra_logged_in, account[1]) else getString(R.string.ra_login)
                summary = getString(if (loggedIn) R.string.ra_logout_hint else R.string.ra_login_hint)
                setOnPreferenceClickListener {
                    if (loggedIn) {
                        NativeLibrary.raLogout()
                        build()
                    } else loginDialog()
                    true
                }
            })
            cat.addPreference(Preference(ctx).apply {
                summary = getString(R.string.ra_softcore_note)
                isSelectable = false
                isIconSpaceReserved = false
            })
        }

        private fun loginDialog() {
            val ctx = requireContext()
            val pad = (16 * resources.displayMetrics.density).toInt()
            val user = android.widget.EditText(ctx).apply { hint = getString(R.string.ra_username); isSingleLine = true }
            val password = android.widget.EditText(ctx).apply {
                hint = getString(R.string.ra_password)
                isSingleLine = true
                inputType = android.text.InputType.TYPE_CLASS_TEXT or android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD
            }
            val box = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(pad, pad / 2, pad, 0)
                addView(user)
                addView(password)
            }
            MaterialAlertDialogBuilder(ctx)
                .setTitle(R.string.ra_login)
                .setView(box)
                .setPositiveButton(R.string.ra_login) { _, _ ->
                    val u = user.text.toString().trim()
                    val p = password.text.toString()
                    Thread {
                        val error = NativeLibrary.raLogin(u, p)
                        activity?.runOnUiThread {
                            val msg = if (error.isEmpty()) getString(R.string.ra_login_ok) else getString(R.string.ra_login_failed, error)
                            android.widget.Toast.makeText(ctx, msg, android.widget.Toast.LENGTH_LONG).show()
                            if (isAdded) build()
                        }
                    }.start()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }

        // ---- a game's version and options (switched through the core: config.ini [Options])

        private fun gameSection(screen: PreferenceScreen, release: String) {
            val ctx = preferenceManager.context
            val error = NativeLibrary.gameSelect(release)
            val cat = category(screen, R.string.cat_game)
            if (error.isNotEmpty()) {
                cat.addPreference(Preference(ctx).apply {
                    title = getString(R.string.options_unavailable); summary = error
                    isSelectable = false; isIconSpaceReserved = false
                })
                return
            }
            val presets = NativeLibrary.gamePresets()
            if (presets.size > 1) {
                val names = presets.dropLast(1).map { it.substringBefore('\t') }
                val current = presets.last().toInt()
                cat.addPreference(ListPreference(ctx).apply {
                    title = getString(R.string.version)
                    isPersistent = false
                    isIconSpaceReserved = false
                    entries = (names + getString(R.string.version_custom)).toTypedArray()
                    entryValues = (names.indices.map { "$it" } + "-1").toTypedArray()
                    value = "$current"
                    summary = if (current >= 0) presets[current].substringAfter('\t') else getString(R.string.version_custom_about)
                    setOnPreferenceChangeListener { _, v ->
                        val p = (v as String).toInt()
                        if (p >= 0) {
                            NativeLibrary.applyPreset(p)
                            build()   // every option changed with it
                        }
                        false
                    }
                })
            }
            var group: PreferenceCategory? = null
            var lastGroup: String? = null
            for (row in NativeLibrary.gameOptions()) {
                val f = row.split('\t')
                if (f.size < 6) continue
                val (index, grp, name, about, credit) = f
                if (grp != lastGroup || group == null) {
                    group = PreferenceCategory(ctx).apply {
                        title = grp.ifEmpty { getString(R.string.options) }; isIconSpaceReserved = false
                    }
                    screen.addPreference(group)
                    lastGroup = grp
                }
                group.addPreference(SwitchPreferenceCompat(ctx).apply {
                    title = name
                    summary = about + if (credit.isNotEmpty()) " (by $credit)" else ""
                    isPersistent = false
                    isIconSpaceReserved = false
                    isChecked = f[5] == "1"
                    setOnPreferenceChangeListener { _, v ->
                        NativeLibrary.setGameOption(index.toInt(), v as Boolean)
                        true
                    }
                })
            }
        }

        // ---- building blocks

        private fun category(screen: PreferenceScreen, title: Int) = PreferenceCategory(preferenceManager.context).also {
            it.title = getString(title)
            it.isIconSpaceReserved = false
            screen.addPreference(it)
        }

        private fun list(cat: PreferenceCategory, key: String, title: Int, entries: Array<String>, values: Array<String>) =
            list(cat, key, getString(title), entries, values)

        private fun list(cat: PreferenceCategory, key: String, title: String, entries: Array<String>, values: Array<String>): ListPreference =
            add(if (shows(key)) cat else null, key, title, entries, values)

        /** (cat null: a row that isn't on this page) */
        private fun add(cat: PreferenceCategory?, key: String, title: String, entries: Array<String>, values: Array<String>): ListPreference =
            ListPreference(preferenceManager.context).also {
                it.key = key
                it.title = title
                it.entries = entries
                it.entryValues = values
                it.dialogTitle = title
                it.isIconSpaceReserved = false
                it.summaryProvider = ListPreference.SimpleSummaryProvider.getInstance()
                cat?.addPreference(it)
            }

        private fun switch(cat: PreferenceCategory, key: String, title: Int, about: Int) =
            switch(cat, key, getString(title), if (about != 0) getString(about) else null)

        private fun switch(cat: PreferenceCategory, key: String, title: String, about: String?): SwitchPreferenceCompat =
            SwitchPreferenceCompat(preferenceManager.context).also {
                it.key = key
                it.title = title
                if (about != null) it.summary = about
                plainSummary[key] = it.summary
                it.isIconSpaceReserved = false
                if (shows(key)) cat.addPreference(it)
            }

        /** The preferences in the order the list shows them (categories are rows too). */
        private fun shown(): List<Preference> {
            val out = ArrayList<Preference>()
            fun walk(group: androidx.preference.PreferenceGroup) {
                for (i in 0 until group.preferenceCount) {
                    val p = group.getPreference(i)
                    if (!p.isVisible) continue
                    out.add(p)
                    if (p is androidx.preference.PreferenceGroup) walk(p)
                }
            }
            preferenceScreen?.let { walk(it) }
            return out
        }

        /** A value with where it comes from: set on this page, or (a game's) from its console's page. */
        private fun marked(key: String, value: CharSequence): CharSequence = when {
            key in own -> getString(if (release != null) R.string.this_game else R.string.this_console, value)
            key in fromConsole -> getString(R.string.from_console, HubData.console(console)?.name ?: getString(R.string.consoles), value)
            else -> value
        }

        /** A console's or a game's page: the settings that are set there say so (touch and hold: back to the layer below). */
        private fun markOwn() {
            if (page == SettingsRows.Page.GLOBAL) return
            val screen = preferenceScreen ?: return
            fun walk(group: androidx.preference.PreferenceGroup) {
                for (i in 0 until group.preferenceCount) {
                    val p = group.getPreference(i)
                    if (p is androidx.preference.PreferenceGroup) { walk(p); continue }
                    val key = p.key ?: continue
                    if (p is ListPreference) {
                        p.summaryProvider = Preference.SummaryProvider<ListPreference> { lp ->
                            // (a value the list doesn't have, set on a PC or by hand: as it is)
                            marked(key, lp.entry ?: values[key] ?: "")
                        }
                    } else if (p is androidx.preference.EditTextPreference) {
                        // (it shows its text through a summary provider, like a list: setting
                        // its summary directly throws "Preference already has a SummaryProvider
                        // set", which crashed every game's Settings: DSU servers is one)
                        p.summaryProvider = Preference.SummaryProvider<androidx.preference.EditTextPreference> { ep ->
                            val v = androidx.preference.EditTextPreference.SimpleSummaryProvider.getInstance().provideSummary(ep) ?: ""
                            marked(key, v)
                        }
                    } else if (p.summaryProvider == null) {
                        // (any other kind with a provider of its own keeps it)
                        val base = plainSummary[key]
                        p.summary = if (key in own || key in fromConsole) marked(key, base ?: "") else base
                    }
                    if (p is ListPreference) p.value = values[key]
                    if (p is SwitchPreferenceCompat) p.isChecked = isOn(values[key])
                    if (p is androidx.preference.EditTextPreference) p.text = values[key]
                }
            }
            walk(screen)
            if (view != null) for (i in 0 until listView.childCount) holdable(listView.getChildAt(i))
        }

        override fun onViewCreated(view: android.view.View, savedInstanceState: Bundle?) {
            super.onViewCreated(view, savedInstanceState)
            if (page == SettingsRows.Page.GLOBAL) return
            // hold a setting that is set on this page: offer the one below it back. As a long press of the row's
            // view, so a held A button and a screen reader's own gesture do the same as a finger
            listView.addOnChildAttachStateChangeListener(object : androidx.recyclerview.widget.RecyclerView.OnChildAttachStateChangeListener {
                override fun onChildViewAttachedToWindow(row: android.view.View) = holdable(row)
                override fun onChildViewDetachedFromWindow(row: android.view.View) {}
            })
        }

        /** A row can be held while its setting is set on this page. */
        private fun holdable(row: android.view.View) {
            val key = shown().getOrNull(listView.getChildAdapterPosition(row))?.key
            if (key != null && key in own) row.setOnLongClickListener { askReset(it); true }
            else { row.setOnLongClickListener(null); row.isLongClickable = false }
        }

        private fun askReset(row: android.view.View) {
            val p = shown().getOrNull(listView.getChildAdapterPosition(row)) ?: return
            val key = p.key ?: return
            if (key !in own) return
            val from = if (key in fromConsole) HubData.console(console)?.name else null
            MaterialAlertDialogBuilder(requireContext())
                .setTitle(p.title)
                .setMessage(when {
                    from != null -> getString(R.string.use_console_one, from)
                    release != null -> getString(R.string.use_global_one)
                    else -> getString(R.string.use_global_console)
                })
                .setPositiveButton(if (from != null) getString(R.string.use_console_short, from) else getString(R.string.use_global_short)) { _, _ ->
                    load(); reset(key); load(); build()
                }
                .setNegativeButton(android.R.string.cancel, null).show()
        }
    }
}
