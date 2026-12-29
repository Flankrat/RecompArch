// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Intent
import android.os.Bundle
import android.widget.SeekBar
import android.widget.LinearLayout
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import android.view.View
import android.widget.FrameLayout
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import androidx.activity.OnBackPressedCallback
import androidx.appcompat.app.AppCompatActivity
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import kotlin.system.exitProcess

/**
 * The game's screen, in the app's ":game" process (AndroidManifest.xml): a full-screen surface
 * the game draws on with Vulkan, the game itself on a thread of its own, and the controllers.
 * The process ends when the game does, so every game starts in a fresh process like on the PC.
 */
class GameActivity : AppCompatActivity(), SurfaceHolder.Callback {
    companion object {
        const val EXTRA_DATA = "data"     // the release's data folder (NativeLibrary.listGames)
        const val EXTRA_RELEASE = "release"   // its release ID (the menu's Settings)
        const val EXTRA_TITLE = "title"
        const val EXTRA_LAYOUT = "layout"     // the on-screen controls that fit (NativeLibrary.touchLayout)
        private var started = false       // the game thread runs once per process
    }

    private val pads = GamepadInput { controllerUsed() }
    private val touchExtra = GamepadInput.Extra()
    private lateinit var touch: TouchControls
    private lateinit var motion: MotionSensors
    private var touchMode = "auto"
    private var surface: View? = null

    /** The on-screen controls' layout: the player's choice for this game, else the one its controller has. */
    private fun currentLayout(): String {
        val release = intent.getStringExtra(EXTRA_RELEASE) ?: ""
        return AppSettings.touchLayoutFor(this, release).ifEmpty { intent.getStringExtra(EXTRA_LAYOUT) ?: "gc" }
    }
    private var menuOpen = false
    private var pausedForBackground = false   // paused because the app left the screen (resumed when it's back)
    private lateinit var fpsView: TextView        // "FPS: n" at the top left while Show frame rate is on
    private var fpsFrames = -1                    // the frame count at the last update
    private var fpsAt = 0L                        // and when (ms)
    private var fpsLine = ""                      // the last "FPS: n" ("" before the first, or while off)


    // the menu's Settings and Controllers: the game takes over what changed when they close
    private val openSettings = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        NativeLibrary.gameCommand("reload-config")
        NativeLibrary.gameCommand("reload-controllers")
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashLog.install(this)
        NativeLibrary.setAppDir(filesDir.absolutePath)
        GamepadInput.usePorts(filesDir)
        // A game process left over from before: the app was closed (swiped away from the
        // recent apps) while a game ran, which ends the screen but Android may keep the
        // process and its game thread. The game thread runs once per process, so a new screen
        // here would start nothing (a black screen). End this process and let the main screen
        // start the game in a fresh one, as Restart does.
        if (started) {
            restart()
            return
        }
        NativeLibrary.messageActivity = this
        NativeLibrary.gameContext = applicationContext
        UsbHid.context = applicationContext
        motion = MotionSensors(this)
        pads.extra = touchExtra
        pads.wiiSideways = intent.getStringExtra(EXTRA_LAYOUT) == "wii-sideways"
        GamepadInput.active = pads
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val view = SurfaceView(this)
        view.holder.addCallback(this)
        // the on-screen controls over the game (Settings > Touch controls: shown until a
        // controller is used, always, or never)
        touchMode = AppSettings.touchControls(this)
        touch = TouchControls(this, { st ->
            touchExtra.buttons = st.buttons; touchExtra.lx = st.lx; touchExtra.ly = st.ly
            touchExtra.rx = st.rx; touchExtra.ry = st.ry; touchExtra.lt = st.lt; touchExtra.rt = st.rt
            pads.sendExtra()
        }, { gameMenu() },
            { x, y, down -> NativeLibrary.setPointer(x, y, down) })
        // (with the on-screen controls hidden, a finger on the game still aims the pointer)
        view.setOnTouchListener { v, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> NativeLibrary.setPointer(e.x / v.width, e.y / v.height, true)
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> NativeLibrary.setPointer(0.5f, 0.5f, false)
            }
            true
        }
        val root = object : FrameLayout(this) {
            // auto: touching the screen brings the controls back after a controller hid them
            override fun onInterceptTouchEvent(ev: MotionEvent): Boolean {
                if (ev.actionMasked == MotionEvent.ACTION_DOWN && touchMode == "auto" && touch.visibility != View.VISIBLE)
                    showTouch(true)
                return false
            }
        }
        touch.setLayout(currentLayout())
        root.addView(view)
        root.addView(touch)
        // the frame rate counter, top left like the desktop's and Dolphin's (above the controls,
        // and takes no touches)
        fpsView = TextView(this).apply {
            // green with a dark outline and no box, as Dolphin's "Show FPS": it stands out on
            // any scene and hides little of the game
            setTextColor(0xFF00FF00.toInt())
            setShadowLayer(3f * resources.displayMetrics.density, 0f, 0f, 0xE0000000.toInt())
            textSize = 14f
            val p = (6 * resources.displayMetrics.density).toInt()
            setPadding(p * 2, p, p * 2, p)
            visibility = View.GONE
            isClickable = false
            isFocusable = false
        }
        root.addView(fpsView, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT).apply {
            val m = (12 * resources.displayMetrics.density).toInt()
            setMargins(m, m, 0, 0)
        })
        surface = view
        setContentView(root)
        showTouch(touchMode != "off")
        hideSystemBars()

        // Back: ask before ending the game (it saves only when the game itself saves)
        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() = gameMenu()
        })

        if (!started) {
            started = true
            val data = intent.getStringExtra(EXTRA_DATA) ?: ""
            // (a big stack: the game's main thread runs the recompiled code)
            Thread(null, {
                NativeLibrary.runGame(arrayOf("--data", data, "--skip-launcher"))
                runOnUiThread { finishAndRemoveTask() }
                exitProcess(0)
            }, "game", 64L shl 20).start()
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    private fun hideSystemBars() {
        window.insetsController?.let {
            it.hide(WindowInsets.Type.systemBars())
            it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }

    private fun showTouch(show: Boolean) {
        if (!show) touch.releaseAll()
        touch.visibility = if (show) View.VISIBLE else View.GONE
        touchExtra.shown = show
        pads.sendExtra()
    }

    /**
     * The game menu (Back, or the controls' menu button), as the desktop hub's Emulation menu
     * and Dolphin's in-game menu: the game pauses while it's open (unless the player chose
     * Pause), and settings and controllers changed from here take effect in the running game.
     */
    private fun gameMenu() {
        if (menuOpen) return
        menuOpen = true
        val wasPaused = NativeLibrary.gamePaused()
        if (!wasPaused) NativeLibrary.gameCommand("pause")
        var stayPaused = wasPaused
        val shown = touch.visibility == View.VISIBLE
        val motion = AppSettings.motion(this)
        val items = mutableListOf<Pair<String, () -> Unit>>(
            getString(if (wasPaused) R.string.resume else R.string.pause) to { stayPaused = !wasPaused },
            getString(R.string.screenshot) to { ui { NativeLibrary.gameCommand("screenshot") } },
            // the fast forward speed on or off (Settings > System; Dolphin's Toggle Frame Limit)
            getString(R.string.fast_forward) to { ui { NativeLibrary.gameCommand("toggle-fast-forward") } },
            // the game's command stream and RAM, for playback without it on a PC (--fifo-play)
            getString(R.string.fifo_record) to { ui { NativeLibrary.gameCommand("fifo-record") } },
            getString(R.string.settings) to { openGameSettings() },
            getString(R.string.controllers) to { openControllers() },
            getString(R.string.mods) to { openMods() },
            getString(if (shown) R.string.hide_touch else R.string.show_touch) to { showTouch(!shown) },
            getString(R.string.touch_layout) to { touchLayoutDialog() },
            getString(R.string.touch_move) to { moveControls() },
            getString(R.string.touch_kind) to { layoutKindDialog() },
            getString(if (motion) R.string.motion_off else R.string.motion_on) to { setMotion(!motion) },
            getString(R.string.reset) to { askReset() },
            getString(R.string.quit) to { askQuit() },
        )
        // the emulated USB toys' figures (Dolphin's Tools > Emulated USB Devices windows), for Wii
        // games, after Mods
        if (NativeLibrary.gameIsWii()) {
            val at = items.indexOfFirst { it.first == getString(R.string.mods) } + 1
            items.add(at, getString(R.string.skylanders_portal) to { openFigures(true) })
            items.add(at + 1, getString(R.string.infinity_base) to { openFigures(false) })
        }
        // a console with two screens: the other one (also the "Swap Screens" hotkey)
        if (NativeLibrary.gameHasTwoScreens()) items.add(1, getString(R.string.swap_screens) to { ui { NativeLibrary.gameCommand("swap-screens") } })
        MaterialAlertDialogBuilder(this)
            .setTitle(intent.getStringExtra(EXTRA_TITLE) ?: getString(R.string.app_name))
            .setItems(items.map { it.first }.toTypedArray()) { _, which -> items[which].second() }
            .setOnDismissListener {
                menuOpen = false
                // (the game goes on, unless the player paused it; a dialog the item opened
                // decides for itself)
                if (!stayPaused && !dialogOpen) NativeLibrary.gameCommand("resume")
            }
            .show()
    }

    private var dialogOpen = false
    private fun ui(block: () -> Unit) = window.decorView.post(block)

    /** A dialog opened from the menu: the game stays paused until it closes. */
    private fun menuDialog(b: MaterialAlertDialogBuilder) {
        dialogOpen = true
        b.setOnDismissListener {
            dialogOpen = false
            NativeLibrary.gameCommand("resume")
        }.show()
    }

    private fun openGameSettings() {
        val release = intent.getStringExtra(EXTRA_RELEASE)
        openSettings.launch(SettingsActivity.intent(this, release, intent.getStringExtra(EXTRA_TITLE))
            .putExtra(SettingsActivity.EXTRA_DATA, intent.getStringExtra(EXTRA_DATA)))
    }

    /** Mods and cheats: they load when the game starts, so the menu offers Reset afterwards. */
    private val openModsScreen = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        android.widget.Toast.makeText(this, R.string.mods_restart_note, android.widget.Toast.LENGTH_LONG).show()
    }

    private fun openMods() {
        openModsScreen.launch(ModsActivity.intent(this, intent.getStringExtra(EXTRA_RELEASE) ?: "", intent.getStringExtra(EXTRA_DATA) ?: "",
            intent.getStringExtra(EXTRA_TITLE) ?: ""))
    }

    /** The Skylanders portal or Infinity base screen (FiguresActivity, this process). */
    private fun openFigures(skylander: Boolean) {
        startActivity(FiguresActivity.intent(this, skylander, intent.getStringExtra(EXTRA_TITLE) ?: ""))
    }

    private fun openControllers() {
        openSettings.launch(Intent(this, ControllersActivity::class.java))
    }

    /** Touch controls: their size and opacity, and the buzz, saved for every game. */
    private fun touchLayoutDialog() {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = (20 * resources.displayMetrics.density).toInt()
            setPadding(pad, pad / 2, pad, 0)
        }
        fun slider(label: Int, key: String, value: Int, min: Int, max: Int) {
            val title = TextView(this).apply { text = getString(label, value) }
            box.addView(title)
            box.addView(SeekBar(this).apply {
                this.max = max - min
                progress = value - min
                setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                    override fun onProgressChanged(bar: SeekBar, p: Int, fromUser: Boolean) {
                        title.text = getString(label, p + min)
                        AppSettings.setInt(this@GameActivity, key, p + min)
                        touch.reloadSettings()
                    }
                    override fun onStartTrackingTouch(bar: SeekBar) {}
                    override fun onStopTrackingTouch(bar: SeekBar) {}
                })
            })
        }
        slider(R.string.touch_size_n, AppSettings.TOUCH_SCALE, AppSettings.touchScale(this), 50, 150)
        slider(R.string.touch_opacity_n, AppSettings.TOUCH_OPACITY, AppSettings.touchOpacity(this), 20, 100)
        box.addView(com.google.android.material.materialswitch.MaterialSwitch(this).apply {
            text = getString(R.string.touch_haptics)
            isChecked = AppSettings.haptics(this@GameActivity)
            setOnCheckedChangeListener { _, on -> AppSettings.setBoolean(this@GameActivity, AppSettings.HAPTICS, on); touch.reloadSettings() }
        })
        showTouch(true)
        menuDialog(MaterialAlertDialogBuilder(this).setTitle(R.string.touch_layout).setView(box)
            .setPositiveButton(android.R.string.ok, null))
    }

    /** Drag the on-screen controls where they should be (Done saves them for this layout). */
    private fun moveControls() {
        showTouch(true)
        dialogOpen = true   // (the game stays paused while they are moved)
        touch.editLayout {
            dialogOpen = false
            NativeLibrary.gameCommand("resume")
        }
    }

    /** Which controller the on-screen controls look like, for this game. */
    private fun layoutKindDialog() {
        val release = intent.getStringExtra(EXTRA_RELEASE) ?: ""
        val values = arrayOf("", "gc", "wii", "wii-sword", "wii-sideways")
        val names = arrayOf(getString(R.string.touch_kind_auto), getString(R.string.touch_kind_gc), getString(R.string.touch_kind_wii),
            getString(R.string.touch_kind_wii_sword), getString(R.string.touch_kind_wii_sideways))
        val current = values.indexOf(AppSettings.touchLayoutFor(this, release)).coerceAtLeast(0)
        menuDialog(MaterialAlertDialogBuilder(this).setTitle(R.string.touch_kind)
            .setSingleChoiceItems(names, current) { d, which ->
                AppSettings.setTouchLayoutFor(this, release, values[which])
                touch.setLayout(currentLayout())
                showTouch(true)
                d.dismiss()
            })
    }

    private fun askReset() {
        menuDialog(MaterialAlertDialogBuilder(this)
            .setTitle(R.string.reset_title)
            .setMessage(R.string.reset_text)
            .setPositiveButton(R.string.reset) { _, _ -> restart() }
            .setNegativeButton(android.R.string.cancel, null))
    }

    /** Reset: the game starts again from the beginning, in a fresh process (the app's main
     *  screen starts it once this process has ended, as the desktop hub does); a game whose
     *  family resets in place (the Xbox 360) does it in this process, as the desktop hub's Reset. */
    private fun restart() {
        if (NativeLibrary.gameResetInPlace()) {
            NativeLibrary.gameCommand("resume")
            return
        }
        startActivity(Intent(this, MainActivity::class.java)
            .putExtra(MainActivity.EXTRA_RESTART_DATA, intent.getStringExtra(EXTRA_DATA))
            .putExtra(MainActivity.EXTRA_RESTART_RELEASE, intent.getStringExtra(EXTRA_RELEASE))
            .putExtra(MainActivity.EXTRA_RESTART_TITLE, intent.getStringExtra(EXTRA_TITLE))
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP))
        finishAndRemoveTask()
        exitProcess(0)
    }

    private fun askQuit() {
        menuDialog(MaterialAlertDialogBuilder(this)
            .setTitle(R.string.quit_title)
            .setMessage(R.string.quit_text)
            .setPositiveButton(R.string.quit) { _, _ ->
                NativeLibrary.gameStop()   // (the Xbox 360 saves and flushes its log first)
                finishAndRemoveTask()
                exitProcess(0)
            }
            .setNegativeButton(android.R.string.cancel, null))
    }

    // ---- motion controls: the phone's accelerometer and gyroscope as player 1's Wii Remote
    // (input/motion.cpp), read while the game is on screen

    private fun setMotion(on: Boolean) {
        AppSettings.setBoolean(this, AppSettings.MOTION, on)
        if (on) motion.start() else motion.stop()
        android.widget.Toast.makeText(this, if (on) R.string.motion_on_note else R.string.motion_off_note,
            android.widget.Toast.LENGTH_LONG).show()
    }

    /** The frame rate counter: frames shown over the last half second, while the setting is on. */
    private val fpsTick = object : Runnable {
        override fun run() {
            val frames = if (started) NativeLibrary.gameFrames() else -1
            val stats = if (started) NativeLibrary.gameStats() else ""
            val now = android.os.SystemClock.elapsedRealtime()
            if (frames < 0) {
                fpsFrames = -1
                fpsLine = ""
            } else {
                if (fpsFrames >= 0 && now > fpsAt)
                    fpsLine = getString(R.string.fps_counter, Math.round((frames - fpsFrames) * 1000.0 / (now - fpsAt)).toInt())
                fpsFrames = frames
                fpsAt = now
            }
            // the frame rate, and the graphics statistics under it (Show graphics statistics)
            val text = listOf(fpsLine, stats).filter { it.isNotEmpty() }.joinToString("\n")
            // (the statistics are 8 lines: smaller and monospaced, so they fit a phone's height
            // over the game and their numbers line up from one update to the next)
            val small = stats.isNotEmpty()
            fpsView.textSize = if (small) 11f else 14f
            fpsView.typeface = if (small) android.graphics.Typeface.MONOSPACE else android.graphics.Typeface.DEFAULT
            fpsView.text = text
            fpsView.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
            fpsView.postDelayed(this, 500)
        }
    }

    override fun onResume() {
        super.onResume()
        fpsFrames = -1
        fpsView.removeCallbacks(fpsTick)
        fpsView.post(fpsTick)
        motion.start()
        if (pausedForBackground) {
            pausedForBackground = false
            if (!menuOpen && !dialogOpen) NativeLibrary.gameCommand("resume")
        }
    }

    override fun onPause() {
        // the game waits while the app isn't on screen (as Dolphin's Android app)
        if (started && !NativeLibrary.gamePaused()) {
            NativeLibrary.gameCommand("pause")
            pausedForBackground = true
        }
        motion.stop()
        fpsView.removeCallbacks(fpsTick)
        touch.releaseAll()
        pads.releaseAll()
        pads.stopRumble()   // (a 10 s buzz the game started shouldn't go on while the app is away)
        super.onPause()
    }

    // ---- the surface the game draws on (window.cpp waits for it, and re-creates its Vulkan
    // surface when it changes: the app going to the background and back)
    override fun surfaceCreated(holder: SurfaceHolder) {}
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) =
        NativeLibrary.surfaceChanged(holder.surface)
    override fun surfaceDestroyed(holder: SurfaceHolder) = NativeLibrary.surfaceDestroyed()

    override fun onDestroy() {
        if (NativeLibrary.messageActivity === this) NativeLibrary.messageActivity = null
        super.onDestroy()
    }

    // ---- controllers (GamepadInput: Pad 1 is the first one used, with the on-screen controls)

    /** A controller was used: in "auto" the on-screen controls make way for it. */
    private fun controllerUsed() {
        if (touchMode == "auto" && touch.visibility == View.VISIBLE) showTouch(false)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean =
        pads.onKey(event) || Keyboard.onKey(event) || super.dispatchKeyEvent(event)

    // a mouse: it aims the pointer and its buttons are keys (Keyboard), wherever it is over the game
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean =
        pads.onMotion(event) || Keyboard.onMouse(event, surface?.width ?: 0, surface?.height ?: 0) ||
            super.dispatchGenericMotionEvent(event)

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (event.isFromSource(android.view.InputDevice.SOURCE_MOUSE) && !menuOpen && !dialogOpen &&
            Keyboard.onMouse(event, surface?.width ?: 0, surface?.height ?: 0)) return true
        return super.dispatchTouchEvent(event)
    }
}
