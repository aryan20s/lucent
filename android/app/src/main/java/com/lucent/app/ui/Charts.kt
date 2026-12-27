package com.lucent.app.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.view.MotionEvent
import android.view.View
import com.lucent.app.R
import org.json.JSONObject

/** One day of the momentum chart and consistency strip (nProgress "rolling"/"daily" points). */
data class DayPoint(
    val label: String, val focus: Long, val work: Long, val hobby: Long, val play: Long,
    val blocks: Int, val qualified: Boolean, val light: Boolean
) {
    /** Chosen time; focus not attributed to a bucket by tracking counts as Work (as on the desktop). */
    fun split(): LongArray {
        val sum = work + hobby + play
        return longArrayOf(work + maxOf(0L, focus - sum), hobby, play)
    }

    companion object {
        fun from(o: JSONObject) = DayPoint(
            o.optString("label"), o.optLong("focus"), o.optLong("work"), o.optLong("hobby"), o.optLong("fun"),
            o.optInt("blocks"), o.optBoolean("qualified"), o.optBoolean("light")
        )
    }
}

/** Base for the small touch charts: tap a part to read it, tap again to clear. */
abstract class TapChart(ctx: Context, private val heightDp: Int) : View(ctx) {
    protected val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    protected val r = RectF()
    var selected = -1
        protected set
    var onSelect: ((Int) -> Unit)? = null

    protected abstract fun indexAt(x: Float): Int

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), context.px(heightDp))
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> return true
            MotionEvent.ACTION_UP -> {
                val i = indexAt(e.x)
                selected = if (i == selected) -1 else i
                onSelect?.invoke(selected)
                invalidate()
                performClick()
                return true
            }
        }
        return super.onTouchEvent(e)
    }

    override fun performClick(): Boolean = super.performClick()

    protected fun well(c: Canvas, radius: Float) {
        paint.style = Paint.Style.FILL
        paint.color = 0x98050C18.toInt()
        r.set(0f, 0f, width.toFloat(), height.toFloat())
        c.drawRoundRect(r, context.pxf(radius), context.pxf(radius), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = context.pxf(1f)
        paint.color = 0x368AC0F6
        c.drawRoundRect(r, context.pxf(radius), context.pxf(radius), paint)
        paint.style = Paint.Style.FILL
    }
}

/** Rolling consistency: active days bright, light days dim, rest days a calm neutral (never red). */
class ConsistencyStrip(ctx: Context, private val days: List<DayPoint>) : TapChart(ctx, 30) {
    private fun geometry(): Triple<Float, Float, Float> {
        val pad = context.pxf(7f)
        val gap = context.pxf(if (days.size > 24) 2.5f else 3.5f)
        val tw = maxOf(context.pxf(4f), (width - pad * 2 - gap * (days.size - 1)) / maxOf(1, days.size))
        return Triple(pad, gap, tw)
    }

    override fun indexAt(x: Float): Int {
        if (days.isEmpty()) return -1
        val (pad, gap, tw) = geometry()
        return ((x - pad) / (tw + gap)).toInt().coerceIn(0, days.size - 1)
    }

    override fun onDraw(c: Canvas) {
        well(c, 8f)
        if (days.isEmpty()) return
        val (pad, gap, tw) = geometry()
        val rad = context.pxf(3.5f)
        days.forEachIndexed { i, d ->
            val x = pad + i * (tw + gap)
            r.set(x, context.pxf(7f), x + tw, height - context.pxf(7f))
            val today = i == days.size - 1
            paint.style = Paint.Style.FILL
            paint.color = when {
                d.qualified -> if (today) context.col(R.color.accent_mint) else 0xCC5CD4FF.toInt()
                d.light -> 0x5754AEFF
                else -> 0x12FFFFFF
            }
            c.drawRoundRect(r, rad, rad, paint)
            if (i == selected || today) {
                paint.style = Paint.Style.STROKE
                paint.strokeWidth = context.pxf(1f)
                paint.color = if (i == selected) context.col(R.color.text_primary) else 0x73BAE8FF
                c.drawRoundRect(r, rad, rad, paint)
            }
        }
    }
}

/** Chosen time per day of the selected range, Work + Hobby + Fun stacked bottom-up, with sparse day labels. */
class MomentumChart(ctx: Context, private val days: List<DayPoint>) : TapChart(ctx, 150) {
    private val labelPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textSize = ctx.pxf(11f)
        textAlign = Paint.Align.CENTER
    }
    private val labelBand get() = context.pxf(20f)

    private fun geometry(): Triple<Float, Float, Float> {
        val pad = context.pxf(10f)
        val gap = context.pxf(if (days.size > 14) 2.5f else 5f)
        val bw = maxOf(context.pxf(3f), (width - pad * 2 - gap * (days.size - 1)) / maxOf(1, days.size))
        return Triple(pad, gap, bw)
    }

    override fun indexAt(x: Float): Int {
        if (days.isEmpty()) return -1
        val (pad, gap, bw) = geometry()
        return ((x - pad + gap / 2) / (bw + gap)).toInt().coerceIn(0, days.size - 1)
    }

    override fun onDraw(c: Canvas) {
        val chartBottom = height - labelBand
        paint.style = Paint.Style.FILL
        paint.color = 0x98050C18.toInt()
        r.set(0f, 0f, width.toFloat(), chartBottom)
        c.drawRoundRect(r, context.pxf(10f), context.pxf(10f), paint)
        if (days.isEmpty()) return
        val max = maxOf(1800L, days.maxOf { it.split().sum() })
        val (pad, gap, bw) = geometry()
        val base = chartBottom - context.pxf(8f)
        val maxH = chartBottom - context.pxf(20f)
        val rad = context.pxf(3f)
        val segGap = context.pxf(2f)
        val any = days.any { it.split().sum() > 0 }
        days.forEachIndexed { i, d ->
            val x = pad + i * (bw + gap)
            val seg = d.split()
            val total = seg.sum()
            val today = i == days.size - 1
            if (total <= 0) {
                paint.color = if (i == selected) 0x47B4D6F8 else 0x12FFFFFF
                r.set(x, base - context.pxf(4f), x + bw, base)
                c.drawRoundRect(r, context.pxf(2f), context.pxf(2f), paint)
            } else {
                val h = maxOf(context.pxf(8f), maxH * (total.toFloat() / max).coerceIn(0f, 1f))
                val n = seg.count { it > 0 }
                val usable = maxOf(context.pxf(4f), h - segGap * (n - 1))
                var bottom = base
                var drawn = 0
                for (s in 0 until 3) {
                    if (seg[s] <= 0) continue
                    val last = drawn + 1 == n
                    val sh = if (last) maxOf(context.pxf(3f), bottom - (base - h)) else maxOf(context.pxf(3f), usable * seg[s] / total)
                    val top = maxOf(base - h, bottom - sh)
                    paint.color = Ui.BUCKET_COLORS[s]
                    r.set(x, top, x + bw, bottom)
                    c.drawRoundRect(r, rad, rad, paint)
                    bottom = top - segGap
                    drawn++
                }
                if (i == selected || today) {
                    paint.style = Paint.Style.STROKE
                    paint.strokeWidth = context.pxf(1.1f)
                    paint.color = if (i == selected) context.col(R.color.text_primary) else 0x73C4EAFF
                    r.set(x, base - h, x + bw, base)
                    c.drawRoundRect(r, rad, rad, paint)
                    paint.style = Paint.Style.FILL
                }
            }
            if (days.size <= 7 || (days.size - 1 - i) % 7 == 0) { // a week: every day; else weekly back from today
                labelPaint.color = context.col(if (today) R.color.accent_cyan else R.color.text_muted)
                c.drawText(d.label, x + bw / 2, height - context.pxf(5f), labelPaint)
            }
        }
        if (!any) {
            labelPaint.color = context.col(R.color.text_muted)
            c.drawText("Start a focus block, hobby session, or activity to build momentum.", width / 2f, chartBottom / 2f, labelPaint)
        }
    }
}

/** A proportional bar of labelled parts (life balance, timeline legend-free). */
class StackBar(ctx: Context, private val parts: List<Pair<Long, Int>>, private val empty: String) : View(ctx) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textSize = ctx.pxf(11.5f)
        textAlign = Paint.Align.CENTER
        color = ctx.col(R.color.text_muted)
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), context.px(20))
    }

    override fun onDraw(c: Canvas) {
        paint.color = 0x98050C18.toInt()
        r.set(0f, 0f, width.toFloat(), height.toFloat())
        c.drawRoundRect(r, context.pxf(6f), context.pxf(6f), paint)
        val total = parts.sumOf { it.first }
        if (total <= 0) {
            c.drawText(empty, width / 2f, height / 2f + text.textSize / 3, text)
            return
        }
        var x = context.pxf(2f)
        val avail = width - context.pxf(4f)
        for ((v, col) in parts) {
            if (v <= 0) continue
            val w = maxOf(context.pxf(4f), avail * v / total)
            paint.color = col
            r.set(x, context.pxf(2f), minOf(width - context.pxf(2f), x + w), height - context.pxf(2f))
            c.drawRoundRect(r, context.pxf(4f), context.pxf(4f), paint)
            x += w + context.pxf(2f)
        }
    }
}

/** One activity interval on the timeline strip. */
data class TimelineSeg(val start: Long, val end: Long, val color: Int, val label: String)

/** Activity Timeline: each interval placed by time across the range; tap one to read it. */
class TimelineStrip(ctx: Context, private val segs: List<TimelineSeg>) : TapChart(ctx, 32) {
    private val t0 = segs.minOfOrNull { it.start } ?: 0L
    private val span = maxOf(60.0, ((segs.maxOfOrNull { it.end } ?: 0L) - t0).toDouble())

    private fun xOf(t: Long): Float = context.pxf(3f) + ((t - t0) / span * (width - context.pxf(6f))).toFloat()

    override fun indexAt(x: Float): Int {
        var best = -1
        var bestD = Float.MAX_VALUE
        segs.forEachIndexed { i, s ->
            val a = xOf(s.start)
            val b = maxOf(a + context.pxf(2f), xOf(s.end))
            val d = if (x in a..b) 0f else minOf(kotlin.math.abs(x - a), kotlin.math.abs(x - b))
            if (d < bestD) { bestD = d; best = i }
        }
        return if (bestD <= context.pxf(12f)) best else -1
    }

    override fun onDraw(c: Canvas) {
        well(c, 8f)
        val rad = context.pxf(3f)
        segs.forEachIndexed { i, s ->
            val a = xOf(s.start)
            val b = minOf(width - context.pxf(3f), maxOf(a + context.pxf(2f), xOf(s.end)))
            paint.style = Paint.Style.FILL
            paint.color = s.color
            r.set(a, context.pxf(3f), b, height - context.pxf(3f))
            c.drawRoundRect(r, rad, rad, paint)
            if (i == selected) {
                paint.style = Paint.Style.STROKE
                paint.strokeWidth = context.pxf(1.2f)
                paint.color = context.col(R.color.text_primary)
                c.drawRoundRect(r, rad, rad, paint)
            }
        }
    }
}
