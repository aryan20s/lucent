package com.lucent.app.ui

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.util.AttributeSet
import android.view.View
import kotlin.math.exp
import kotlin.math.pow

/**
 * Single-Canvas Keyboard & Mouse Heatmap view.
 * Avoids inflating 30+ child Views so Stats stays locked at 60fps on older phones.
 */
class HeatmapView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    var showMouse = false
        set(value) {
            field = value
            invalidate()
        }

    private val keyLabels = arrayOf(
        "Q","W","E","R","T","Y","U","I","O","P","Bksp",
        "A","S","D","F","G","H","J","K","L","Enter",
        "Shift","Z","X","C","V","B","N","M","Space"
    )
    private val keyCounts = IntArray(30)

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val borderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 1.5f
    }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFFF6FBFF.toInt()
        textAlign = Paint.Align.CENTER
    }
    private val mutedPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xAA9AB8DA.toInt()
        textAlign = Paint.Align.CENTER
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val dp = resources.displayMetrics.density
        val pad = 10f * dp
        val w = width - pad * 2f
        val h = height - pad * 2f
        if (w <= 0f || h <= 0f) return

        if (!showMouse) {
            drawKeyboard(canvas, pad, w, h, dp)
        } else {
            drawEmptyMousePlaceholder(canvas, w, h, dp)
        }
    }

    private fun drawKeyboard(canvas: Canvas, pad: Float, w: Float, h: Float, dp: Float) {
        val starts = intArrayOf(0, 11, 21)
        val counts = intArrayOf(11, 10, 9)
        val gap = 4f * dp
        val rowH = (h - gap * 2f) / 3f
        val maxK = keyCounts.maxOrNull()?.coerceAtLeast(1) ?: 1
        textPaint.textSize = 10.5f * dp
        val textOffset = -(textPaint.descent() + textPaint.ascent()) * 0.5f

        for (r in 0..2) {
            var totalU = 0f
            for (c in 0 until counts[r]) {
                val idx = starts[r] + c
                totalU += when (idx) { 29 -> 3f; 10, 20, 21 -> 1.5f; else -> 1f }
            }
            val avail = w - gap * (counts[r] - 1)
            var x = pad
            val y = pad + r * (rowH + gap)
            for (c in 0 until counts[r]) {
                val idx = starts[r] + c
                val u = when (idx) { 29 -> 3f; 10, 20, 21 -> 1.5f; else -> 1f }
                val kw = avail * (u / totalU)
                val cnt = keyCounts[idx]
                val ratio = cnt.toFloat() / maxK.toFloat()
                val alpha = if (cnt == 0) 16 else ((0.14f + 0.68f * ratio.pow(0.62f)) * 255f).toInt().coerceIn(24, 215)
                fillPaint.color = (alpha shl 24) or 0x44AEFF
                borderPaint.color = ((alpha / 2 + 36).coerceAtMost(180) shl 24) or 0xC4EAFF
                canvas.drawRoundRect(x, y, x + kw, y + rowH, 5f * dp, 5f * dp, fillPaint)
                canvas.drawRoundRect(x, y, x + kw, y + rowH, 5f * dp, 5f * dp, borderPaint)
                val paint = if (cnt == 0) mutedPaint.apply { textSize = 10.5f * dp } else textPaint
                canvas.drawText(keyLabels[idx], x + kw * 0.5f, y + rowH * 0.5f + textOffset, paint)
                x += kw + gap
            }
        }
    }

    private fun drawEmptyMousePlaceholder(canvas: Canvas, w: Float, h: Float, dp: Float) {
        mutedPaint.textSize = 12.5f * dp
        val cy = height * 0.5f
        canvas.drawText("No desktop pointer data synced yet", width * 0.5f, cy, mutedPaint)
    }
}
