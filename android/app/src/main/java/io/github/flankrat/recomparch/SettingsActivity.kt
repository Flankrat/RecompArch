// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.content.Intent
import android.os.Bundle
import android.provider.OpenableColumns
import androidx.activity.result.contract.ActivityResultContracts
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.widget.FrameLayout
import android.widget.LinearLayout
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import androidx.preference.ListPreference
import androidx.preference.Preference
import androidx.preference.PreferenceCategory
import androidx.preference.PreferenceDataStore
import androidx.preference.PreferenceFragmentCompat
import androidx.preference.PreferenceScreen
import androidx.preference.SwitchPreferenceCompat
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.dialog.MaterialAlertDialogBuilder

/**
 * Settings, as the desktop hub's: the global ones, or a game's (EXTRA_RELEASE), which are the
 * global ones with that game's own changes on top, like Dolphin's per-game settings. A setting
 * the game sets for itself is marked; the menu puts them all back to the global ones. A game's
 * screen also has its version and options (its build's patches, from its code library).
 * Everything is saved at once in config.ini; a game reads it when it starts.
 */
class SettingsActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_RELEASE = "release"   // a release ID: that game's settings; none: the global ones
        const val EXTRA_TITLE = "title"
        const val EXTRA_DATA = "data"         // the release's data folder (Report this game)

        fun intent(context: Context, release: String? = null, title: String? = null) =
            Intent(context, SettingsActivity::class.java).putExtra(EXTRA_RELEASE, release).putExtra(EXTRA_TITLE, title)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        val release = intent.getStringExtra(EXTRA_RELEASE)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val toolbar = MaterialToolbar(this).apply {
            title = intent.getStringExtra(EXTRA_TITLE) ?: getString(R.string.settings)
            subtitle = if (release != null) getString(R.string.game_settings_note) else null
            setNavigationIcon(R.drawable.ic_back)
            setNavigationOnClickListener { finish() }
        }
        root.addView(toolbar)
        val frame = FrameLayout(this).apply { id = R.id.settings_frame }
        root.addView(frame, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.updatePadding(left = bars.left, top = bars.top, right = bars.right, bottom = bars.bottom)
            insets
        }
        setContentView(root)
        val fragment = if (savedInstanceState == null) SettingsFragment().also {
            it.arguments = Bundle().apply { putString(EXTRA_RELEASE, release) }
            supportFragmentManager.beginTransaction().replace(R.id.settings_frame, it).commit()
        } else supportFragmentManager.findFragmentById(R.id.settings_frame) as SettingsFragment
        if (release != null) toolbar.menu.add(R.string.report_game).setOnMenuItemClickListener {
            Reports.reportGame(this, release, intent.getStringExtra(EXTRA_DATA) ?: "")
            true
        }
        if (release != null) toolbar.menu.add(R.string.use_global).setOnMenuItemClickListener {
            (supportFragmentManager.findFragmentById(R.id.settings_frame) as? SettingsFragment ?: fragment).resetAll()
            true
        }
    }

    class SettingsFragment : PreferenceFragmentCompat() {
        private var release: String? = null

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
                    else { NativeLibrary.settingsSet("gba", "rom$which", path); "" }
                }
            } ?: getString(R.string.gba_read_failed)
            if (result.isNotEmpty())
                MaterialAlertDialogBuilder(ctx).setTitle(R.string.gba_integrated).setMessage(result)
                    .setPositiveButton(android.R.string.ok, null).show()
            load()
            build()
        }
        private val values = HashMap<String, String>()   // "section/key" -> config.ini value
        private val own = HashSet<String>()              // set for this game only
        private val plainSummary = HashMap<String, CharSequence?>()

        /** Settings read and written as config.ini lines through the core. */
        private inner class Store : PreferenceDataStore() {
            override fun getString(key: String, defValue: String?) = values[key] ?: defValue
            override fun getBoolean(key: String, defValue: Boolean) = values[key]?.let { it == "true" } ?: defValue
            override fun putString(key: String, value: String?) = put(key, value ?: "")
            override fun putBoolean(key: String, value: Boolean) = put(key, if (value) "true" else "false")
        }

        private fun put(key: String, value: String) {
            val (section, name) = key.split('/', limit = 2)
            NativeLibrary.settingsSet(section, name, value)
            load()
            markOwn()
        }

        /** The settings in use, from the core: their values, and which the game sets itself. */
        private fun load() {
            val r = NativeLibrary.settingsOpen(release ?: "")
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
        }

        fun resetAll() {
            for (key in own.toList()) {
                val (section, name) = key.split('/', limit = 2)
                NativeLibrary.settingsReset(section, name)
            }
            load()
            build()
        }

        override fun onCreatePreferences(savedInstanceState: Bundle?, rootKey: String?) {
            release = arguments?.getString(EXTRA_RELEASE)
            preferenceManager.preferenceDataStore = Store()
            load()
            build()
        }

        private fun build() {
            val ctx = preferenceManager.context
            val screen = preferenceManager.createPreferenceScreen(ctx)
            preferenceScreen = screen
            plainSummary.clear()
            release?.let { gameSection(screen, it) }

            val video = category(screen, R.string.cat_graphics)
            list(video, "video/internal_scale", R.string.internal_scale,
                arrayOf("1× (640×528)", "2× (1280×1056)", "3× (1920×1584)", "4× (2560×2112)", "5× (3200×2640)", "6× (3840×3168)"),
                arrayOf("1", "2", "3", "4", "5", "6"))
            list(video, "video/frame_rate", R.string.frame_rate,
                arrayOf(getString(R.string.frame_rate_original), getString(R.string.frame_rate_60)), arrayOf("30", "60"))
            list(video, "video/aspect_ratio", R.string.aspect_ratio,
                arrayOf(getString(R.string.aspect_auto), "16:9", "4:3", getString(R.string.aspect_stretch)),
                arrayOf("auto", "16:9", "4:3", "stretch"))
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
            release?.let { rel ->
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
            if (release == null) switch(system, "system/check_updates", R.string.check_updates, R.string.check_updates_about)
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
            if (release == null) input.addPreference(ListPreference(ctx).also {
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
            switch(input, "input/rumble", R.string.rumble, 0)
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
            input.addPreference(Preference(ctx).apply {
                title = getString(R.string.gba_bios)
                summary = getString(if (NativeLibrary.gbaHasBios()) R.string.gba_bios_set else R.string.gba_bios_missing)
                isIconSpaceReserved = false
                setOnPreferenceClickListener { gbaPick = 0; pickGba.launch(arrayOf("*/*")); true }
            })
            for (i in 1..4) {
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
                                else { NativeLibrary.settingsSet("gba", "rom$i", ""); load(); build() }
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
            input.addPreference(androidx.preference.EditTextPreference(ctx).also {
                it.key = "input/dsu_servers"
                it.title = getString(R.string.dsu_servers)
                it.dialogTitle = it.title
                it.isIconSpaceReserved = false
                it.summaryProvider = androidx.preference.EditTextPreference.SimpleSummaryProvider.getInstance()
            })

            if (release == null) achievements(screen)

            val binds = category(screen, R.string.cat_buttons)
            val buttons = arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "BACK", "LS", "RS", "UP", "DOWN", "LEFT", "RIGHT", "NONE")
            for (row in NativeLibrary.bindActions(release ?: "")) {
                val (key, name) = row.split('\t', limit = 2)
                list(binds, "input/$key", name, buttons, buttons)
            }
            screen.addPreference(Preference(ctx).apply {
                summary = getString(R.string.settings_apply_note)
                isSelectable = false
                isIconSpaceReserved = false
            })
            markOwn()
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
            ListPreference(preferenceManager.context).also {
                it.key = key
                it.title = title
                it.entries = entries
                it.entryValues = values
                it.dialogTitle = title
                it.isIconSpaceReserved = false
                it.summaryProvider = ListPreference.SimpleSummaryProvider.getInstance()
                cat.addPreference(it)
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
                cat.addPreference(it)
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

        /** A game's screen: the settings this game sets for itself say so (tap and hold: back to the global one). */
        private fun markOwn() {
            if (release == null) return
            val screen = preferenceScreen ?: return
            fun walk(group: androidx.preference.PreferenceGroup) {
                for (i in 0 until group.preferenceCount) {
                    val p = group.getPreference(i)
                    if (p is androidx.preference.PreferenceGroup) { walk(p); continue }
                    val key = p.key ?: continue
                    val mine = key in own
                    if (p is ListPreference) {
                        p.summaryProvider = Preference.SummaryProvider<ListPreference> { lp ->
                            val v = lp.entry ?: ""
                            if (key in own) getString(R.string.this_game, v) else v
                        }
                    } else if (p is androidx.preference.EditTextPreference) {
                        // (it shows its text through a summary provider, like a list: setting
                        // its summary directly throws "Preference already has a SummaryProvider
                        // set", which crashed every game's Settings: DSU servers is one)
                        p.summaryProvider = Preference.SummaryProvider<androidx.preference.EditTextPreference> { ep ->
                            val v = androidx.preference.EditTextPreference.SimpleSummaryProvider.getInstance().provideSummary(ep) ?: ""
                            if (key in own) getString(R.string.this_game, v) else v
                        }
                    } else if (p.summaryProvider == null) {
                        // (any other kind with a provider of its own keeps it)
                        val base = plainSummary[key]
                        p.summary = if (mine) getString(R.string.this_game, base ?: "") else base
                    }
                    if (p is ListPreference) p.value = values[key]
                    if (p is SwitchPreferenceCompat) p.isChecked = values[key] == "true"
                    if (p is androidx.preference.EditTextPreference) p.text = values[key]
                }
            }
            walk(screen)
        }

        override fun onViewCreated(view: android.view.View, savedInstanceState: Bundle?) {
            super.onViewCreated(view, savedInstanceState)
            if (release == null) return
            // tap and hold a setting the game sets itself: offer the global one back
            listView.addOnItemTouchListener(object : androidx.recyclerview.widget.RecyclerView.SimpleOnItemTouchListener() {
                val detector = android.view.GestureDetector(requireContext(), object : android.view.GestureDetector.SimpleOnGestureListener() {
                    override fun onLongPress(e: android.view.MotionEvent) {
                        val child = listView.findChildViewUnder(e.x, e.y) ?: return
                        val p = shown().getOrNull(listView.getChildAdapterPosition(child)) ?: return
                        val key = p.key ?: return
                        if (key !in own) return
                        MaterialAlertDialogBuilder(requireContext())
                            .setTitle(p.title)
                            .setMessage(R.string.use_global_one)
                            .setPositiveButton(R.string.use_global_short) { _, _ ->
                                val (section, name) = key.split('/', limit = 2)
                                NativeLibrary.settingsReset(section, name)
                                load(); markOwn()
                            }
                            .setNegativeButton(android.R.string.cancel, null).show()
                    }
                })
                override fun onInterceptTouchEvent(rv: androidx.recyclerview.widget.RecyclerView, e: android.view.MotionEvent): Boolean {
                    detector.onTouchEvent(e)
                    return false
                }
            })
        }
    }
}
