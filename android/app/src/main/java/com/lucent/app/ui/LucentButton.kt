package com.lucent.app.ui

import android.content.Context
import android.view.Gravity
import android.widget.TextView
import com.lucent.app.R

/** The app's button sizes: one text size and padding per role, so buttons look the same everywhere. */
enum class ButtonSize(val textSp: Float, val padHDp: Int, val padVDp: Int) {
    /** Glyph-only row actions (♪, ×). */
    Icon(12f, 9, 5),
    /** Inline row actions in lists and cards. */
    Compact(12f, 10, 8),
    /** Dialog actions. */
    Regular(12.5f, 12, 10),
    /** Full-width actions on the full-screen reminder. */
    Large(13.5f, 14, 13)
}

/**
 * Creates a Lucent button: a centered TextView on one of the button drawables
 * (btn_glass, btn_jewel, btn_crimson).
 */
fun lucentButton(
    ctx: Context,
    label: String,
    background: Int = R.drawable.btn_glass,
    size: ButtonSize = ButtonSize.Compact,
    textColor: Int = R.color.text_primary,
    onClick: () -> Unit
): TextView {
    val dp = ctx.resources.displayMetrics.density
    return TextView(ctx).apply {
        text = label
        textSize = size.textSp
        gravity = Gravity.CENTER
        setTextColor(ctx.getColor(textColor))
        setBackgroundResource(background)
        val h = (size.padHDp * dp).toInt()
        val v = (size.padVDp * dp).toInt()
        setPadding(h, v, h, v)
        setOnClickListener { onClick() }
    }
}
