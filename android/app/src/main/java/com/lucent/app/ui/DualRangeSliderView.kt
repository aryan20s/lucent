package com.lucent.app.ui

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.util.AttributeSet
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Lightweight single-Canvas dual-thumb Pitch Range (From - To Hz) slider.
 */
class DualRangeSliderView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    var minLimit = 120f
    var maxLimit = 1100f
    var minGap = 60f
    var lowValue = 200f
    var highValue = 500f

    var onChanged: ((Float, Float) -> Unit)? = null
    var onReleased: ((Float, Float) -> Unit)? = null

    private var activeThumb = 0 // 0=none, 1=low, 2=high

    private val trackPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x33A0CEFF
        strokeCap = Paint.Cap.ROUND
    }
    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF5EEAD4.toInt()
        strokeCap = Paint.Cap.ROUND
    }
    private val thumbPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF5CD4FF.toInt()
        style = Paint.Style.FILL
    }
    private val rimPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xEEF6FBFF.toInt()
        style = Paint.Style.STROKE
    }

    fun setRange(lo: Float, hi: Float) {
        lowValue = lo.coerceIn(minLimit, maxLimit - minGap)
        highValue = hi.coerceIn(lowValue + minGap, maxLimit)
        invalidate()
    }

    private fun padX(): Float = 14f * resources.displayMetrics.density

    private fun valToX(v: Float): Float {
        val p = padX()
        val span = (width - p * 2f).coerceAtLeast(1f)
        return p + ((v - minLimit) / (maxLimit - minLimit)) * span
    }

    private fun xToVal(x: Float): Float {
        val p = padX()
        val span = (width - p * 2f).coerceAtLeast(1f)
        val t = ((x - p) / span).coerceIn(0f, 1f)
        val raw = minLimit + t * (maxLimit - minLimit)
        return (raw / 10f).roundToInt() * 10f
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val dp = resources.displayMetrics.density
        val cy = height * 0.5f
        val p = padX()
        trackPaint.strokeWidth = 4f * dp
        fillPaint.strokeWidth = 4f * dp
        rimPaint.strokeWidth = 1.5f * dp

        canvas.drawLine(p, cy, width - p, cy, trackPaint)
        val x1 = valToX(lowValue)
        val x2 = valToX(highValue)
        canvas.drawLine(x1, cy, x2, cy, fillPaint)

        val r = 7.5f * dp
        canvas.drawCircle(x1, cy, r, thumbPaint)
        canvas.drawCircle(x1, cy, r, rimPaint)
        canvas.drawCircle(x2, cy, r, thumbPaint)
        canvas.drawCircle(x2, cy, r, rimPaint)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                val x1 = valToX(lowValue)
                val x2 = valToX(highValue)
                activeThumb = if (abs(event.x - x1) <= abs(event.x - x2)) 1 else 2
                updateTouch(event.x)
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                if (activeThumb != 0) updateTouch(event.x)
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                parent?.requestDisallowInterceptTouchEvent(false)
                if (activeThumb != 0) {
                    activeThumb = 0
                    onReleased?.invoke(lowValue, highValue)
                }
                return true
            }
        }
        return super.onTouchEvent(event)
    }

    private fun updateTouch(x: Float) {
        val v = xToVal(x)
        if (activeThumb == 1) {
            lowValue = v.coerceIn(minLimit, highValue - minGap)
        } else if (activeThumb == 2) {
            highValue = v.coerceIn(lowValue + minGap, maxLimit)
        }
        invalidate()
        onChanged?.invoke(lowValue, highValue)
    }
}
