package com.lucent.app.ui

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.util.AttributeSet
import android.view.View

/**
 * Single-Canvas lightweight motif visualizer (zero child View inflation overhead on old phones).
 */
class MotifDotsView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    private var norms: FloatArray = floatArrayOf(0.2f, 0.7f, 0.4f, 0.9f)
    private var litIndex: Int = -1

    private val dotPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.FILL
    }
    private val bgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x55040A16
        style = Paint.Style.FILL
    }

    fun setMotif(values: FloatArray) {
        norms = values
        litIndex = -1
        invalidate()
    }

    fun animatePlayback(stepSec: Float) {
        removeCallbacks(null)
        val stepMs = (stepSec * 1000f).toLong().coerceAtLeast(100L)
        for (i in norms.indices) {
            postDelayed({
                litIndex = i
                invalidate()
            }, i * stepMs)
        }
        postDelayed({
            litIndex = -1
            invalidate()
        }, norms.size * stepMs + 350L)
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f || norms.isEmpty()) return

        val compact = h < 34f * resources.displayMetrics.density
        if (!compact) {
            canvas.drawRoundRect(0f, 0f, w, h, 16f, 16f, bgPaint)
        }

        val count = norms.size
        val span = w / count
        val dp = resources.displayMetrics.density
        for (i in 0 until count) {
            val lit = (i == litIndex)
            dotPaint.color = if (lit) 0xFF6EF0CF.toInt() else 0xAA84CEFF.toInt()
            val cx = span * (i + 0.5f)
            if (compact) {
                val barH = (0.35f + norms[i] * 0.65f) * h
                val halfW = 2.5f * dp
                canvas.drawRoundRect(cx - halfW, h - barH, cx + halfW, h, halfW, halfW, dotPaint)
            } else {
                val pad = 10f * dp
                val cy = (h - pad) - norms[i] * (h - pad * 2f)
                val r = (if (lit) 6.5f else 4.8f) * dp
                canvas.drawCircle(cx, cy, r, dotPaint)
            }
        }
    }
}
