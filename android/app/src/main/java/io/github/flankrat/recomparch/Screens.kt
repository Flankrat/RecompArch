// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.view.View
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import com.google.android.material.appbar.MaterialToolbar
import com.google.android.material.card.MaterialCardView
import com.google.android.material.color.MaterialColors
import kotlin.math.max

/* What the app's list screens have in common: the frame with its title and Back, and the parts of a row. */

internal fun Context.dp(v: Int) = (v * resources.displayMetrics.density).toInt()

/** A screen of the app: a title with Back over the content, clear of the system's bars (edge to edge). */
internal fun AppCompatActivity.screen(title: String, content: View): MaterialToolbar {
    val toolbar = MaterialToolbar(this).apply {
        this.title = title
        setNavigationIcon(R.drawable.ic_back)
        navigationContentDescription = getString(R.string.back)
        setNavigationOnClickListener { onBackPressedDispatcher.onBackPressed() }
    }
    val root = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(toolbar, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        addView(content, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
    }
    keepClearOfBars(root)
    setContentView(root)
    return toolbar
}

internal fun keepClearOfBars(root: View) {
    ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
        val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
        v.updatePadding(left = bars.left, top = bars.top, right = bars.right, bottom = bars.bottom)
        insets
    }
}

internal fun Context.text(value: CharSequence, appearance: Int = com.google.android.material.R.style.TextAppearance_Material3_BodyMedium) =
    TextView(this).apply {
        text = value
        setTextAppearance(appearance)
    }

/** A row that leads somewhere: a card with a title and the lines under it, read out as one. */
internal fun Context.cardRow(title: String, lines: List<View>, click: () -> Unit): MaterialCardView {
    val box = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(16), dp(12), dp(16), dp(12))
        minimumHeight = dp(56)
        addView(text(title, com.google.android.material.R.style.TextAppearance_Material3_TitleMedium))
        lines.forEach { addView(it) }
    }
    return MaterialCardView(this).apply {
        isClickable = true
        isFocusable = true
        addView(box)
        ViewCompat.setScreenReaderFocusable(this, true)
        setOnClickListener { click() }
    }
}

/** A section's title: a heading for a screen reader, which can go from one to the next. */
internal fun Context.heading(value: CharSequence) =
    text(value, com.google.android.material.R.style.TextAppearance_Material3_TitleSmall).apply {
        setPadding(dp(4), dp(20), dp(4), dp(4))
        ViewCompat.setAccessibilityHeading(this, true)
    }

/** A short word in an outline ("Experimental"): the word says it, the colour only helps. */
internal fun Context.badge(value: String, good: Boolean) =
    text(value, com.google.android.material.R.style.TextAppearance_Material3_LabelMedium).apply {
        val color = statusColor(good)
        setTextColor(color)
        background = android.graphics.drawable.GradientDrawable().apply {
            cornerRadius = dp(6).toFloat()
            setStroke(max(1, dp(1)), color)
        }
        setPadding(dp(8), dp(2), dp(8), dp(2))
    }

/** Green or amber as in the desktop's list, in shades that can be read on a light and on a dark card. */
internal fun Context.statusColor(good: Boolean): Int {
    val dark = MaterialColors.isColorLight(MaterialColors.getColor(this, com.google.android.material.R.attr.colorOnSurface, 0))
    return when {
        good -> if (dark) 0xFF73CC66.toInt() else 0xFF1E6B1A.toInt()
        else -> if (dark) 0xFFF2BF4D.toInt() else 0xFF7A4B00.toInt()
    }
}

/** Views side by side that go on in the next line when there is no room (large text, a narrow screen). */
internal class WrapRow(context: Context, private val atEnd: Boolean = false, private val gap: Int = 0) : ViewGroup(context) {
    override fun onMeasure(widthSpec: Int, heightSpec: Int) {
        val limit = if (MeasureSpec.getMode(widthSpec) == MeasureSpec.UNSPECIFIED) Int.MAX_VALUE else MeasureSpec.getSize(widthSpec)
        val inner = limit - paddingLeft - paddingRight
        for (v in shown()) measureChild(v, MeasureSpec.makeMeasureSpec(limit, if (limit == Int.MAX_VALUE) MeasureSpec.UNSPECIFIED else MeasureSpec.AT_MOST),
            MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED))
        val lines = lines(inner)
        val w = (lines.maxOfOrNull { width(it) } ?: 0) + paddingLeft + paddingRight
        val h = lines.sumOf { l -> l.maxOf { it.measuredHeight } } + gap * max(0, lines.size - 1) + paddingTop + paddingBottom
        setMeasuredDimension(resolveSize(w, widthSpec), resolveSize(h, heightSpec))
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val inner = r - l - paddingLeft - paddingRight
        val rtl = layoutDirection == LAYOUT_DIRECTION_RTL
        var y = paddingTop
        for (line in lines(inner)) {
            val h = line.maxOf { it.measuredHeight }
            var x = if (atEnd) max(0, inner - width(line)) else 0
            for (v in line) {
                val at = paddingLeft + if (rtl) inner - x - v.measuredWidth else x
                val top = y + (h - v.measuredHeight) / 2
                v.layout(at, top, at + v.measuredWidth, top + v.measuredHeight)
                x += v.measuredWidth + gap
            }
            y += h + gap
        }
    }

    private fun shown() = (0 until childCount).map { getChildAt(it) }.filter { it.visibility != GONE }
    private fun width(line: List<View>) = line.sumOf { it.measuredWidth } + gap * (line.size - 1)
    private fun lines(room: Int): List<List<View>> {
        val out = ArrayList<MutableList<View>>()
        var used = 0
        for (v in shown()) {
            if (out.isEmpty() || used + gap + v.measuredWidth > room) { out.add(arrayListOf(v)); used = v.measuredWidth }
            else { out.last().add(v); used += gap + v.measuredWidth }
        }
        return out
    }
}

/** What stands in for a game's missing picture: a plain field with a stripe in a colour made from its title. */
internal class LabelView(context: Context, title: String) : View(context) {
    private val field = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = MaterialColors.getColor(context, com.google.android.material.R.attr.colorSurfaceContainerHighest, 0xFF808080.toInt())
    }
    private val stripe = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF000000.toInt() or GameLabel.ink(title) }
    private val r = RectF()

    override fun onDraw(canvas: Canvas) {
        val corner = context.dp(6).toFloat()
        r.set(paddingLeft.toFloat(), paddingTop.toFloat(), (width - paddingRight).toFloat(), (height - paddingBottom).toFloat())
        canvas.drawRoundRect(r, corner, corner, field)
        canvas.save()
        if (layoutDirection == LAYOUT_DIRECTION_RTL) canvas.clipRect(r.right - context.dp(8), r.top, r.right, r.bottom)
        else canvas.clipRect(r.left, r.top, r.left + context.dp(8), r.bottom)
        canvas.drawRoundRect(r, corner, corner, stripe)
        canvas.restore()
    }
}
