// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import kotlin.math.hypot
import kotlin.math.min

/**
 * On-screen controls drawn over the game, in the layout of the controller the game reads:
 *  - "gc": a GameCube controller (main stick, C-stick, D-pad, A B X Y, Z, L, R, Start);
 *  - "wii": a Wii Remote with a Nunchuk (A, B, 1, 2, −, HOME, +, D-pad, the Nunchuk's stick, C, Z),
 *    with Swing and Shake added in games played with sword motions ("wii-sword");
 *  - "wii-sideways": a Wii Remote held sideways (D-pad, 1, 2, A, B, −, HOME, +).
 * They report as controller 1 in the same terms as a real gamepad (input/gamepad.h's PAD bits,
 * sticks and triggers), each button sending what the core's built-in controls turn into that
 * button of that controller (input/motion.cpp: A = A, B = B, 1/2 = the stick clicks, C/Z =
 * LB/RB, −/+ = Back/Start, the left stick = the Nunchuk's; held sideways: 2 = A, 1 = X, A = Y).
 *
 * Several fingers at once: each finger holds what it first touched. A stick follows the finger
 * from where it went down. A finger touching none of them aims the Wii Remote pointer
 * (onPointer: 0..1 across the view), as the mouse does on a PC. Their size, opacity and buzz are
 * the app's settings, and each layout's controls can be dragged where the player wants them
 * (editLayout; kept in AppSettings).
 */
@SuppressLint("ViewConstructor")
class TouchControls(context: Context, private val onChange: (State) -> Unit, private val onMenu: () -> Unit,
                    private val onPointer: (Float, Float, Boolean) -> Unit) : View(context) {
    /** What the controls hold now. */
    class State {
        var buttons = 0
        var lx = 0; var ly = 0; var rx = 0; var ry = 0
        var lt = 0; var rt = 0
    }

    private enum class Kind { BUTTON, STICK, DPAD, MENU }

    /** A control: where it sits by default is in units (a tenth of the shorter side) from a corner. */
    private class Control(val id: String, val kind: Kind, val label: String, val bit: Int, val trigger: Int = 0,
                          val leftOrRight: Int, val topOrBottom: Int, val ux: Float, val uy: Float, val ur: Float) {
        var cx = 0f; var cy = 0f; var r = 0f            // where (a circle; the D-pad's square half size)
        var held = false
        var dx = 0f; var dy = 0f                         // a stick's offset, -1..1
        var dpad = 0                                     // the D-pad's direction bits
    }

    // corners: x from the left (0), the right (1) or the middle (2); y from the top (0) or the bottom (1)
    private fun c(id: String, kind: Kind, label: String, bit: Int, xFrom: Int, yFrom: Int, ux: Float, uy: Float, ur: Float, trigger: Int = 0) =
        Control(id, kind, label, bit, trigger, xFrom, yFrom, ux, uy, ur)

    private fun layoutOf(name: String): List<Control> {
        val g = GamepadInput
        val menu = c("menu", Kind.MENU, "☰", 0, 2, 0, 0f, 0.7f, 0.45f)
        return when (name) {
            "wii", "wii-sword" -> listOfNotNull(
                c("nunchuk", Kind.STICK, "", 0, 0, 1, 2.6f, 2.6f, 1.6f),
                c("c", Kind.BUTTON, "C", g.LB, 0, 0, 1.4f, 1.3f, 0.65f),
                c("z", Kind.BUTTON, "Z", g.RB, 0, 0, 1.4f, 3.0f, 0.75f),
                c("dpad", Kind.DPAD, "", 0, 1, 0, 2.2f, 2.3f, 0.95f),
                c("a", Kind.BUTTON, "A", g.A, 1, 1, 3.0f, 3.4f, 0.95f),
                c("b", Kind.BUTTON, "B", g.B, 1, 1, 4.7f, 2.3f, 0.7f),
                c("one", Kind.BUTTON, "1", g.LTHUMB, 1, 1, 1.3f, 2.2f, 0.55f),
                c("two", Kind.BUTTON, "2", g.RTHUMB, 1, 1, 1.3f, 0.9f, 0.55f),
                c("minus", Kind.BUTTON, "−", g.BACK, 2, 1, -1.4f, 0.9f, 0.45f),
                c("home", Kind.BUTTON, "HOME", g.HOME, 2, 1, 0f, 0.9f, 0.45f),
                c("plus", Kind.BUTTON, "+", g.START, 2, 1, 1.4f, 0.9f, 0.45f),
                if (name == "wii-sword") c("swing", Kind.BUTTON, "SWING", g.X, 1, 1, 4.9f, 4.4f, 0.65f) else null,
                if (name == "wii-sword") c("shake", Kind.BUTTON, "SHAKE", g.Y, 0, 1, 5.2f, 1.3f, 0.6f) else null,
                menu)
            "wii-sideways" -> listOf(
                c("dpad", Kind.DPAD, "", 0, 0, 1, 2.4f, 2.6f, 1.25f),
                c("two", Kind.BUTTON, "2", g.A, 1, 1, 1.6f, 2.2f, 0.85f),
                c("one", Kind.BUTTON, "1", g.X, 1, 1, 3.6f, 2.8f, 0.85f),
                c("a", Kind.BUTTON, "A", g.Y, 1, 0, 2.0f, 1.6f, 0.6f),
                c("b", Kind.BUTTON, "B", g.B, 1, 0, 3.8f, 1.6f, 0.6f),
                c("minus", Kind.BUTTON, "−", g.BACK, 2, 1, -1.4f, 0.9f, 0.45f),
                c("home", Kind.BUTTON, "HOME", g.HOME, 2, 1, 0f, 0.9f, 0.45f),
                c("plus", Kind.BUTTON, "+", g.START, 2, 1, 1.4f, 0.9f, 0.45f),
                menu)
            else -> listOf(
                c("main", Kind.STICK, "", 0, 0, 1, 2.6f, 2.6f, 1.6f),
                c("dpad", Kind.DPAD, "", 0, 0, 1, 2.0f, 6.2f, 0.95f),
                c("l", Kind.BUTTON, "L", 0, 0, 0, 1.4f, 1.3f, 0.75f, trigger = 1),
                c("a", Kind.BUTTON, "A", g.A, 1, 1, 3.0f, 3.4f, 0.95f),
                c("b", Kind.BUTTON, "B", g.B, 1, 1, 4.65f, 2.35f, 0.6f),
                c("x", Kind.BUTTON, "X", g.X, 1, 1, 1.2f, 3.85f, 0.65f),
                c("y", Kind.BUTTON, "Y", g.Y, 1, 1, 3.35f, 5.2f, 0.65f),
                c("cstick", Kind.STICK, "C", 1, 1, 1, 1.3f, 1.1f, 0.9f),
                c("r", Kind.BUTTON, "R", 0, 1, 0, 1.4f, 1.3f, 0.75f, trigger = 2),
                c("z", Kind.BUTTON, "Z", g.RB, 1, 0, 1.4f, 3.0f, 0.6f),
                c("start", Kind.BUTTON, "START", g.START, 2, 1, 0f, 0.9f, 0.55f),
                menu)
        }
    }

    var layout = "gc"
        private set
    private var controls: List<Control> = layoutOf(layout)

    // the D-pad's four arms (placed with it)
    private val dpadBits = intArrayOf(GamepadInput.DPAD_UP, GamepadInput.DPAD_DOWN, GamepadInput.DPAD_LEFT, GamepadInput.DPAD_RIGHT)
    private val dpadRects = Array(4) { RectF() }

    private val fingers = HashMap<Int, Control>()                // pointer ID -> what it holds
    private val anchor = HashMap<Int, Pair<Float, Float>>()      // a stick's finger: where it went down
    private val state = State()
    private var pointerId = -1                                   // the finger aiming the pointer, if any
    private var scale = AppSettings.touchScale(context) / 100f
    private var opacity = AppSettings.touchOpacity(context) / 100f
    private var haptics = AppSettings.haptics(context)

    // moving the controls (editLayout): the control being dragged, the Done and Reset buttons
    private var editing = false
    private var onEditDone: (() -> Unit)? = null
    private var dragging: Control? = null
    private var dragOffset = 0f to 0f
    private val doneRect = RectF()
    private val resetRect = RectF()

    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER; isFakeBoldText = true }

    init {
        isHapticFeedbackEnabled = true
    }

    /** The layout for the controller the game reads ("gc", "wii", "wii-sword", "wii-sideways"). */
    fun setLayout(name: String) {
        releaseAll()
        layout = name
        controls = layoutOf(name)
        place()
        invalidate()
    }

    /** The settings changed (the game menu's Touch controls): size, opacity and buzz again. */
    fun reloadSettings() {
        scale = AppSettings.touchScale(context) / 100f
        opacity = AppSettings.touchOpacity(context) / 100f
        haptics = AppSettings.haptics(context)
        place()
        invalidate()
    }

    /** Drag the controls where they should be; Done saves them (done is called), Reset puts them back. */
    fun editLayout(done: () -> Unit) {
        releaseAll()
        editing = true
        onEditDone = done
        invalidate()
    }

    /** An alpha times the opacity setting. */
    private fun a(alpha: Int) = (alpha * opacity).toInt().coerceIn(0, 255)

    private fun buzz() {
        if (haptics) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) = place()

    /** Lays the controls out for the screen: sizes from its shorter side (times the size
     *  setting), each where the player dragged it (saved as a fraction of the screen) or by default. */
    private fun place() {
        val w = width; val h = height
        if (w == 0 || h == 0) return
        val u = min(w, h) / 10f * scale              // one unit: a tenth of the shorter side
        ring.strokeWidth = u * 0.06f
        ring.color = Color.argb(a(150), 255, 255, 255)
        text.color = Color.argb(a(200), 255, 255, 255)
        text.textSize = u * 0.45f
        val saved = AppSettings.touchPositions(context, layout)
        for (c in controls) {
            c.r = c.ur * u
            val p = saved[c.id]
            if (p != null) { c.cx = p.first * w; c.cy = p.second * h }
            else {
                c.cx = when (c.leftOrRight) { 0 -> c.ux * u; 1 -> w - c.ux * u; else -> w / 2f + c.ux * u }
                c.cy = if (c.topOrBottom == 0) c.uy * u else h - c.uy * u
            }
        }
        placeDpad()
        val bw = u * 1.6f; val bh = u * 0.6f
        doneRect.set(w / 2f + u * 0.2f, u * 1.4f, w / 2f + u * 0.2f + bw, u * 1.4f + bh)
        resetRect.set(w / 2f - u * 0.2f - bw, u * 1.4f, w / 2f - u * 0.2f, u * 1.4f + bh)
    }

    private fun placeDpad() {
        val dpad = controls.firstOrNull { it.kind == Kind.DPAD } ?: return
        val s = dpad.r; val t = s / 3f; val cx = dpad.cx; val cy = dpad.cy
        dpadRects[0].set(cx - t, cy - s, cx + t, cy - t)
        dpadRects[1].set(cx - t, cy + t, cx + t, cy + s)
        dpadRects[2].set(cx - s, cy - t, cx - t, cy + t)
        dpadRects[3].set(cx + t, cy - t, cx + s, cy + t)
    }

    override fun onDraw(canvas: Canvas) {
        for (c in controls) {
            fill.color = if (c.held) Color.argb(a(120), 255, 255, 255) else Color.argb(a(55), 255, 255, 255)
            when (c.kind) {
                Kind.STICK -> {
                    canvas.drawCircle(c.cx, c.cy, c.r, ring)
                    val kx = c.cx + c.dx * c.r * 0.6f; val ky = c.cy + c.dy * c.r * 0.6f
                    fill.color = if (c.held) Color.argb(a(150), 255, 255, 255) else Color.argb(a(80), 255, 255, 255)
                    canvas.drawCircle(kx, ky, c.r * 0.45f, fill)
                    if (c.label.isNotEmpty()) canvas.drawText(c.label, kx, ky + text.textSize * 0.35f, text)
                }
                Kind.DPAD -> {
                    val t = c.r / 3f
                    for (k in dpadBits.indices) {
                        fill.color = if (c.dpad and dpadBits[k] != 0) Color.argb(a(130), 255, 255, 255) else Color.argb(a(55), 255, 255, 255)
                        canvas.drawRoundRect(dpadRects[k], t * 0.3f, t * 0.3f, fill)
                    }
                }
                else -> {
                    canvas.drawCircle(c.cx, c.cy, c.r, fill)
                    canvas.drawCircle(c.cx, c.cy, c.r, ring)
                    val size = text.textSize
                    if (c.label.length > 2) text.textSize = size * (if (c.label.length > 4) 0.45f else 0.6f)
                    canvas.drawText(c.label, c.cx, c.cy + text.textSize * 0.35f, text)
                    text.textSize = size
                }
            }
            if (editing) canvas.drawCircle(c.cx, c.cy, c.r * 1.15f, ring)
        }
        if (editing) {
            // the Done and Reset buttons while the controls are being moved
            for ((rect, label) in listOf(doneRect to context.getString(R.string.done), resetRect to context.getString(R.string.reset_layout))) {
                fill.color = Color.argb(200, 30, 30, 30)
                canvas.drawRoundRect(rect, rect.height() / 2, rect.height() / 2, fill)
                canvas.drawRoundRect(rect, rect.height() / 2, rect.height() / 2, ring)
                canvas.drawText(label, rect.centerX(), rect.centerY() + text.textSize * 0.35f, text)
            }
        }
    }

    /** The control a finger going down at (px, py) takes: the nearest one within reach. */
    private fun hit(px: Float, py: Float, any: Boolean = false): Control? {
        var best: Control? = null
        var bestD = Float.MAX_VALUE
        for (c in controls) {
            if (!any && fingers.containsValue(c) && c.kind != Kind.BUTTON) continue
            val reach = if (c.kind == Kind.STICK) c.r * 1.3f else c.r * 1.35f
            val d = hypot(px - c.cx, py - c.cy)
            if (d <= reach && d / reach < bestD) { best = c; bestD = d / reach }
        }
        return best
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (editing) return editTouch(e)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val i = e.actionIndex
                val id = e.getPointerId(i)
                val c = hit(e.getX(i), e.getY(i))
                if (c == null) {
                    // (no control there: this finger aims the pointer, if none does yet)
                    if (pointerId < 0) {
                        pointerId = id
                        onPointer(e.getX(i) / width, e.getY(i) / height, true)
                    }
                    return true
                }
                if (c.kind == Kind.MENU) { buzz(); onMenu(); return true }
                fingers[id] = c
                anchor[id] = e.getX(i) to e.getY(i)
                c.held = true
                buzz()
                move(c, id, e.getX(i), e.getY(i))
            }
            MotionEvent.ACTION_MOVE -> for (i in 0 until e.pointerCount) {
                val id = e.getPointerId(i)
                fingers[id]?.let { move(it, id, e.getX(i), e.getY(i)) }
                if (id == pointerId) onPointer(e.getX(i) / width, e.getY(i) / height, true)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                val up = e.getPointerId(e.actionIndex)
                if (e.actionMasked == MotionEvent.ACTION_CANCEL || up == pointerId) {
                    if (pointerId >= 0) onPointer(0.5f, 0.5f, false)
                    pointerId = -1
                }
                val ids = if (e.actionMasked == MotionEvent.ACTION_CANCEL) fingers.keys.toList() else listOf(up)
                for (id in ids) {
                    val c = fingers.remove(id) ?: continue
                    anchor.remove(id)
                    if (!fingers.containsValue(c)) { c.held = false; c.dx = 0f; c.dy = 0f; c.dpad = 0 }
                }
            }
        }
        update()
        return true
    }

    /** Moving the controls: drag one; Done saves where they are, Reset puts them back. */
    private fun editTouch(e: MotionEvent): Boolean {
        val x = e.x; val y = e.y
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                if (doneRect.contains(x, y)) {
                    AppSettings.setTouchPositions(context, layout, controls.associate { it.id to (it.cx / width to it.cy / height) })
                    editing = false
                    onEditDone?.invoke()
                    invalidate()
                    return true
                }
                if (resetRect.contains(x, y)) {
                    AppSettings.setTouchPositions(context, layout, emptyMap())
                    place()
                    invalidate()
                    return true
                }
                dragging = hit(x, y, any = true)?.also { dragOffset = (it.cx - x) to (it.cy - y) }
            }
            MotionEvent.ACTION_MOVE -> dragging?.let {
                it.cx = (x + dragOffset.first).coerceIn(0f, width.toFloat())
                it.cy = (y + dragOffset.second).coerceIn(0f, height.toFloat())
                if (it.kind == Kind.DPAD) placeDpad()
                invalidate()
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> dragging = null
        }
        return true
    }

    /** A finger moved on what it holds: a stick's offset from where it went down; the D-pad's direction. */
    private fun move(c: Control, id: Int, px: Float, py: Float) {
        when (c.kind) {
            Kind.STICK -> {
                val (ox, oy) = anchor[id] ?: (c.cx to c.cy)
                var dx = (px - ox) / (c.r * 0.8f); var dy = (py - oy) / (c.r * 0.8f)
                val len = hypot(dx, dy)
                if (len > 1f) { dx /= len; dy /= len }
                c.dx = dx; c.dy = dy
            }
            Kind.DPAD -> {
                val dx = px - c.cx; val dy = py - c.cy
                val dead = c.r * 0.25f
                c.dpad = (if (dx < -dead) GamepadInput.DPAD_LEFT else 0) or (if (dx > dead) GamepadInput.DPAD_RIGHT else 0) or
                    (if (dy < -dead) GamepadInput.DPAD_UP else 0) or (if (dy > dead) GamepadInput.DPAD_DOWN else 0)
            }
            else -> {}
        }
    }

    /** The controls' state to the game, and redrawn. */
    private fun update() {
        var buttons = 0
        var lt = 0; var rt = 0
        var lx = 0f; var ly = 0f; var rx = 0f; var ry = 0f
        for (c in controls) {
            if (c.kind == Kind.STICK) {
                // the first stick is the left one (main stick, Nunchuk), the "C" one the right
                if (c.bit == 1) { rx = c.dx; ry = c.dy } else { lx = c.dx; ly = c.dy }
            }
            if (!c.held) continue
            buttons = buttons or c.bit.takeIf { c.kind != Kind.STICK }.let { it ?: 0 }
            if (c.kind == Kind.DPAD) buttons = buttons or c.dpad
            if (c.trigger == 1) lt = 255
            if (c.trigger == 2) rt = 255
        }
        state.buttons = buttons
        state.lt = lt; state.rt = rt
        // (the game's stick Y points up, the screen's down)
        state.lx = (lx * 32767).toInt(); state.ly = (-ly * 32767).toInt()
        state.rx = (rx * 32767).toInt(); state.ry = (-ry * 32767).toInt()
        onChange(state)
        invalidate()
    }

    /** Lets go of everything (hidden, or the app left). */
    fun releaseAll() {
        fingers.clear(); anchor.clear()
        if (pointerId >= 0) onPointer(0.5f, 0.5f, false)
        pointerId = -1
        for (c in controls) { c.held = false; c.dx = 0f; c.dy = 0f; c.dpad = 0 }
        update()
    }
}
