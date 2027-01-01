package com.lucent.app.ui

import android.app.Dialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.text.InputType
import android.text.TextUtils
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import com.lucent.app.R
import kotlin.math.ceil
import kotlin.math.min
import kotlin.math.round

/** Layout rhythm shared by every screen, the Android counterpart of the desktop theme constants. */
object Dims {
    const val PAGE = 16
    const val CARD_PAD = 16
    const val CARD_GAP = 12
    const val ROW_H = 56
    const val ROW_GAP = 6
    const val BTN_GAP = 8
    const val RADIUS = 10f
    const val CARD_RADIUS = 14f
}

enum class TextType(val sp: Float, val medium: Boolean) {
    Display(40f, false),
    H1(20f, true),
    Title(16f, true),
    H2(15f, true),
    Body(14f, false),
    BodyBold(14f, true),
    Small(12.5f, false),
    SmallBold(12.5f, true)
}

enum class Btn { Primary, Neutral, Destructive, Flat }

/** Glyph buttons (♪, ×, ↻), inline row actions, dialog actions, and full-width reminder actions. */
enum class ButtonSize(val textSp: Float, val padHDp: Int, val minHDp: Int) {
    Icon(14f, 0, 40),
    Compact(13f, 12, 40),
    Regular(13.5f, 16, 44),
    Large(14.5f, 16, 52)
}

fun Context.px(dp: Int): Int = (dp * resources.displayMetrics.density + 0.5f).toInt()
fun Context.pxf(dp: Float): Float = dp * resources.displayMetrics.density
fun Context.col(res: Int): Int = getColor(res)

private val MEDIUM: Typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)

object Ui {
    // Bucket colours, as on the desktop: Work sapphire, Hobby violet, Fun mint, Drift pink.
    val BUCKET_COLORS = intArrayOf(0xF54C9EFF.toInt(), 0xF5B08EFF.toInt(), 0xF56EF0CF.toInt(), 0xF5FF92A8.toInt())

    fun round(ctx: Context, fill: Int, stroke: Int = 0, radiusDp: Float = Dims.RADIUS): GradientDrawable =
        GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = ctx.pxf(radiusDp)
            setColor(fill)
            if (stroke != 0) setStroke(ctx.px(1), stroke)
        }

    fun gradient(ctx: Context, top: Int, bottom: Int, stroke: Int, radiusDp: Float): GradientDrawable =
        GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, intArrayOf(top, bottom)).apply {
            cornerRadius = ctx.pxf(radiusDp)
            setStroke(ctx.px(1), stroke)
        }

    fun ripple(ctx: Context, content: Drawable?, radiusDp: Float = Dims.RADIUS): Drawable =
        RippleDrawable(ColorStateList.valueOf(0x33BFE6FF), content, round(ctx, Color.WHITE, 0, radiusDp))

    fun wellBg(ctx: Context): Drawable = round(ctx, 0x98050C18.toInt(), 0x368AC0F6, Dims.RADIUS)
    fun cardBg(ctx: Context): Drawable = gradient(ctx, 0x3A244472, 0x4810203A, 0x2EB8E0FF, Dims.CARD_RADIUS)
    fun fieldBg(ctx: Context, error: Boolean = false): Drawable =
        round(ctx, 0x8A050C18.toInt(), if (error) 0xC8FF92A8.toInt() else 0x4A8AC0F6, Dims.RADIUS)

    private fun buttonBg(ctx: Context, style: Btn): Drawable = when (style) {
        Btn.Primary -> gradient(ctx, 0xB854AEFF.toInt(), 0xC4226EE0.toInt(), 0x88B2E4FF.toInt(), Dims.RADIUS)
        Btn.Destructive -> gradient(ctx, 0xA0E85472.toInt(), 0xB8A82444.toInt(), 0x82FFA8BC.toInt(), Dims.RADIUS)
        Btn.Neutral -> gradient(ctx, 0x24FFFFFF, 0x1282B8F2, 0x3BC8E8FF, Dims.RADIUS)
        Btn.Flat -> round(ctx, Color.TRANSPARENT)
    }

    fun text(ctx: Context, s: CharSequence, type: TextType = TextType.Body, color: Int = R.color.text_primary): TextView =
        TextView(ctx).apply {
            text = s
            textSize = type.sp
            setTextColor(ctx.col(color))
            if (type.medium) typeface = MEDIUM
            includeFontPadding = true
        }

    /** A single line that ends in "…" when it does not fit. */
    fun line(ctx: Context, s: CharSequence, type: TextType = TextType.Body, color: Int = R.color.text_primary): TextView =
        text(ctx, s, type, color).apply {
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }

    fun button(
        ctx: Context, label: String, style: Btn = Btn.Neutral, size: ButtonSize = ButtonSize.Compact,
        enabled: Boolean = true, onClick: () -> Unit
    ): TextView = TextView(ctx).apply {
        text = label
        textSize = size.textSp
        typeface = MEDIUM
        gravity = Gravity.CENTER
        maxLines = 1
        setTextColor(ctx.col(if (style == Btn.Flat) R.color.accent_cyan else R.color.text_primary))
        background = ripple(ctx, buttonBg(ctx, style))
        val h = ctx.px(size.padHDp)
        setPadding(h, 0, h, 0)
        minHeight = ctx.px(size.minHDp)
        minimumHeight = ctx.px(size.minHDp)
        if (size == ButtonSize.Icon) {
            minWidth = ctx.px(size.minHDp)
            minimumWidth = ctx.px(size.minHDp)
        }
        isEnabled = enabled
        alpha = if (enabled) 1f else 0.45f
        isFocusable = true
        setOnClickListener { onClick() }
    }

    /** The arrow that takes something back, drawn as on the desktop. */
    fun undo(ctx: Context, description: String, onClick: () -> Unit): View = object : View(ctx) {
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeWidth = ctx.pxf(1.6f)
            color = ctx.col(R.color.text_secondary)
        }
        private val arrow = Path().apply {
            val u = ctx.pxf(1.2f)
            moveTo(-2.7f * u, -6.3f * u); lineTo(-6.3f * u, -2.7f * u); lineTo(-2.7f * u, 0.9f * u)
            moveTo(-6.3f * u, -2.7f * u); lineTo(2.3f * u, -2.7f * u)
            arcTo(RectF(-1.8f * u, -2.7f * u, 6.4f * u, 5.5f * u), -90f, 180f)
            lineTo(-1.8f * u, 5.5f * u)
        }

        override fun onMeasure(w: Int, h: Int) = ctx.px(ButtonSize.Icon.minHDp).let { setMeasuredDimension(it, it) }

        override fun onDraw(canvas: Canvas) {
            canvas.translate(width / 2f, height / 2f)
            canvas.drawPath(arrow, paint)
        }
    }.apply {
        background = ripple(ctx, null)
        contentDescription = description
        isFocusable = true
        setOnClickListener { onClick() }
    }

    fun setEnabled(v: View, enabled: Boolean) {
        v.isEnabled = enabled
        v.alpha = if (enabled) 1f else 0.45f
    }

    fun vbox(ctx: Context): LinearLayout = LinearLayout(ctx).apply { orientation = LinearLayout.VERTICAL }

    fun hbox(ctx: Context): LinearLayout = LinearLayout(ctx).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
    }

    fun spacer(ctx: Context): View = View(ctx).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) }

    fun lp(w: Int = ViewGroup.LayoutParams.MATCH_PARENT, h: Int = ViewGroup.LayoutParams.WRAP_CONTENT, weight: Float = 0f) =
        LinearLayout.LayoutParams(w, h, weight)

    fun gapTop(v: View, ctx: Context, dp: Int): View {
        val p = (v.layoutParams as? LinearLayout.LayoutParams) ?: lp()
        p.topMargin = ctx.px(dp)
        v.layoutParams = p
        return v
    }

    fun gapStart(v: View, ctx: Context, dp: Int): View {
        val p = (v.layoutParams as? LinearLayout.LayoutParams) ?: lp(ViewGroup.LayoutParams.WRAP_CONTENT)
        p.marginStart = ctx.px(dp)
        v.layoutParams = p
        return v
    }

    /** A row of buttons packed to one side, 8 dp apart. */
    fun buttonRow(ctx: Context, buttons: List<View>, end: Boolean = false): LinearLayout = hbox(ctx).apply {
        if (end) addView(spacer(ctx))
        buttons.forEachIndexed { i, b ->
            addView(b, lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { if (i > 0) marginStart = ctx.px(Dims.BTN_GAP) })
        }
    }

    /** The scrolling page every tab draws into. */
    fun page(ctx: Context): Pair<ScrollView, LinearLayout> {
        val content = vbox(ctx).apply {
            setPadding(ctx.px(Dims.PAGE), ctx.px(Dims.PAGE), ctx.px(Dims.PAGE), ctx.px(Dims.PAGE + 8))
        }
        val scroll = ScrollView(ctx).apply {
            isFillViewport = true
            addView(content, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        return scroll to content
    }

    /** Page heading with its actions on the right, like the desktop page headers. */
    fun pageHeader(ctx: Context, title: String, actions: List<View> = emptyList()): LinearLayout = hbox(ctx).apply {
        addView(line(ctx, title, TextType.H1), lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        actions.forEach { addView(it, lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(Dims.BTN_GAP) }) }
        layoutParams = lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) }
    }

    /** A card with an optional title line and trailing actions. Children go in the returned box. */
    fun card(ctx: Context, title: String? = null, actions: List<View> = emptyList(), trailing: View? = null): LinearLayout {
        val c = vbox(ctx).apply {
            background = cardBg(ctx)
            val p = ctx.px(Dims.CARD_PAD)
            setPadding(p, p, p, p)
            layoutParams = lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) }
        }
        if (title != null) {
            val head = hbox(ctx).apply { minimumHeight = ctx.px(28) }
            head.addView(line(ctx, title, TextType.H2, R.color.text_secondary), lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            trailing?.let { head.addView(it, lp(ViewGroup.LayoutParams.WRAP_CONTENT)) }
            actions.forEach { head.addView(it, lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(Dims.BTN_GAP) }) }
            c.addView(head, lp().apply { bottomMargin = ctx.px(10) })
        }
        return c
    }

    /**
     * A list row: title and optional subtitle on the left, trailing views on the right. A row with
     * [onClick] opens its item (the Android form of the desktop's "Edit…").
     */
    fun row(
        ctx: Context, title: CharSequence, subtitle: CharSequence? = null, trailing: List<View> = emptyList(),
        leading: View? = null, titleColor: Int = R.color.text_primary, onClick: (() -> Unit)? = null
    ): LinearLayout = hbox(ctx).apply {
        minimumHeight = ctx.px(Dims.ROW_H)
        val padH = ctx.px(12)
        setPadding(padH, ctx.px(8), ctx.px(8), ctx.px(8))
        background = if (onClick != null) ripple(ctx, wellBg(ctx)) else wellBg(ctx)
        if (onClick != null) setOnClickListener { onClick() }
        // A leading view keeps its own size (a plain View at WRAP_CONTENT would take the whole row)
        leading?.let {
            val own = it.layoutParams
            val p = if (own != null) LinearLayout.LayoutParams(own.width, own.height) else lp(ViewGroup.LayoutParams.WRAP_CONTENT)
            addView(it, p.apply { marginEnd = ctx.px(12) })
        }
        val texts = vbox(ctx)
        texts.addView(line(ctx, title, TextType.BodyBold, titleColor))
        if (!subtitle.isNullOrEmpty()) texts.addView(line(ctx, subtitle, TextType.Small, R.color.text_muted).apply {
            maxLines = 2 // a sentence wraps rather than being cut off
            setPadding(0, ctx.px(2), 0, 0)
        })
        addView(texts, lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        trailing.forEach { addView(it, lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(Dims.BTN_GAP) }) }
        layoutParams = lp().apply { bottomMargin = ctx.px(Dims.ROW_GAP) }
    }

    fun pill(ctx: Context, s: String, color: Int): TextView = TextView(ctx).apply {
        text = s
        textSize = 12f
        typeface = MEDIUM
        setTextColor(color)
        maxLines = 1
        background = round(ctx, (color and 0x00FFFFFF) or 0x2E000000, 0, 11f)
        setPadding(ctx.px(10), ctx.px(3), ctx.px(10), ctx.px(3))
    }

    /** Empty state: what is missing, one line on why it matters, and the action that fixes it. */
    fun placeholder(ctx: Context, title: String, body: String, action: String? = null, onAction: (() -> Unit)? = null): LinearLayout =
        vbox(ctx).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(ctx.px(12), ctx.px(14), ctx.px(12), ctx.px(10))
            addView(text(ctx, title, TextType.BodyBold).apply { gravity = Gravity.CENTER })
            addView(text(ctx, body, TextType.Small, R.color.text_muted).apply {
                gravity = Gravity.CENTER
                setPadding(0, ctx.px(4), 0, 0)
            })
            if (action != null && onAction != null) {
                addView(button(ctx, action, Btn.Neutral, onClick = onAction),
                    lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = ctx.px(12) })
            }
        }

    /** A calm inline message inside a card or dialog (KDE InlineMessage). */
    fun inlineMessage(ctx: Context, s: String, color: Int = R.color.accent_cyan): TextView = TextView(ctx).apply {
        text = s
        textSize = 13f
        setTextColor(ctx.col(R.color.text_primary))
        background = round(ctx, (ctx.col(color) and 0x00FFFFFF) or 0x24000000, (ctx.col(color) and 0x00FFFFFF) or 0x66000000)
        setPadding(ctx.px(12), ctx.px(10), ctx.px(12), ctx.px(10))
        layoutParams = lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) }
    }

    fun switch(ctx: Context, checked: Boolean, onChange: (Boolean) -> Unit): Switch = Switch(ctx).apply {
        isChecked = checked
        thumbTintList = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
            intArrayOf(ctx.col(R.color.accent_cyan), 0xFFB8C8DA.toInt())
        )
        trackTintList = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
            intArrayOf(0x995CD4FF.toInt(), 0x55607890)
        )
        setOnCheckedChangeListener { _, v -> onChange(v) }
    }

    fun switchRow(ctx: Context, title: String, checked: Boolean, subtitle: String? = null, onChange: (Boolean) -> Unit): LinearLayout {
        val sw = switch(ctx, checked, onChange)
        return row(ctx, title, subtitle, trailing = listOf(sw), onClick = { sw.toggle() })
    }

    /** A key/value row (detail sheets). */
    fun keyValue(ctx: Context, key: String, value: String): LinearLayout = hbox(ctx).apply {
        gravity = Gravity.TOP
        addView(text(ctx, key, TextType.Small, R.color.text_muted), lp(ctx.px(96)))
        addView(text(ctx, value, TextType.Small), lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        layoutParams = lp().apply { bottomMargin = ctx.px(8) }
    }

    fun durText(m: Int): String = when {
        m < 60 -> "$m min"
        m % 60 == 0 -> "${m / 60} h"
        else -> "${m / 60} h ${m % 60} min"
    }

    fun hm(secs: Long): String {
        val s = secs.coerceAtLeast(0)
        return when {
            s >= 3600 -> if ((s % 3600) / 60 > 0) "${s / 3600} h ${(s % 3600) / 60} min" else "${s / 3600} h"
            s >= 60 -> "${s / 60} min"
            else -> "$s s"
        }
    }

    fun hhmm(minuteOfDay: Int): String {
        val m = ((minuteOfDay % 1440) + 1440) % 1440
        return String.format(java.util.Locale.US, "%02d:%02d", m / 60, m % 60)
    }

    fun span(start: Int, dur: Int): String = "${hhmm(start)} – ${hhmm(start + dur)}"

    fun parseHhmm(s: String): Int {
        val m = Regex("^\\s*(\\d{1,2}):(\\d{2})\\s*$").find(s) ?: return -1
        val h = m.groupValues[1].toInt()
        val mi = m.groupValues[2].toInt()
        return if (h in 0..23 && mi in 0..59) h * 60 + mi else -1
    }

    /** Options that fill the row, or scroll sideways when they need more; the chosen one is in view. */
    fun scrolling(seg: Segmented): HorizontalScrollView = HorizontalScrollView(seg.context).apply {
        isFillViewport = true
        isHorizontalScrollBarEnabled = false
        addView(seg)
        post {
            val on = seg.getChildAt(seg.selected) ?: return@post
            scrollTo(maxOf(0, on.left - (width - on.width) / 2), 0)
        }
    }

    fun count(n: Int, one: String, many: String) = "$n ${if (n == 1) one else many}"
}

/**
 * A label, its field and the field's InlineMessage. Errors appear only after a save attempt, and
 * the first bad field takes focus — the same validation the desktop dialogs use.
 */
class LabeledField(
    ctx: Context, label: String?, hint: String, value: String = "",
    inputType: Int = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES,
    multiline: Boolean = false, trailing: View? = null, wraps: Boolean = false
) {
    val view: LinearLayout = Ui.vbox(ctx).apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(12) } }
    val edit: EditText = EditText(ctx).apply {
        setText(value)
        this.hint = hint
        textSize = 14.5f
        setTextColor(ctx.col(R.color.text_primary))
        setHintTextColor(ctx.col(R.color.text_muted))
        background = Ui.fieldBg(ctx)
        setPadding(ctx.px(12), ctx.px(10), ctx.px(12), ctx.px(10))
        minHeight = ctx.px(44)
        this.inputType = if (multiline) inputType or InputType.TYPE_TEXT_FLAG_MULTI_LINE else inputType
        if (!multiline) {
            maxLines = 1
            isSingleLine = true
            imeOptions = EditorInfo.IME_ACTION_NEXT
            if (wraps) {
                // Still one line of text, shown on as many as it needs
                setHorizontallyScrolling(false)
                maxLines = Int.MAX_VALUE
            }
        }
    }
    private val message: TextView = Ui.text(ctx, "", TextType.Small, R.color.accent_pink).apply {
        visibility = View.GONE
        setPadding(ctx.px(2), ctx.px(4), 0, 0)
    }
    private val ctxRef = ctx

    init {
        if (label != null) view.addView(Ui.text(ctx, label, TextType.Small, R.color.text_secondary).apply { setPadding(ctx.px(2), 0, 0, ctx.px(6)) })
        if (trailing == null) {
            view.addView(edit, Ui.lp())
        } else {
            // A control inside the field's end; the text stops short of it
            edit.setPadding(ctx.px(12), ctx.px(10), ctx.px(44), ctx.px(10))
            view.addView(FrameLayout(ctx).apply {
                addView(edit, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
                addView(trailing, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.CENTER_VERTICAL))
            }, Ui.lp())
        }
        view.addView(message)
    }

    val value: String get() = edit.text.toString().trim()

    fun error(msg: String?) {
        if (msg.isNullOrEmpty()) {
            message.visibility = View.GONE
            edit.background = Ui.fieldBg(ctxRef)
        } else {
            message.text = msg
            message.visibility = View.VISIBLE
            edit.background = Ui.fieldBg(ctxRef, true)
        }
    }
}

/** KDE-style segmented choice: one selected option, all visible. */
class Segmented(
    private val ctx: Context, labels: List<String>, selected: Int, private val onSelect: (Int) -> Unit
) : LinearLayout(ctx) {
    private val items = mutableListOf<TextView>()
    var selected: Int = selected
        private set

    init {
        orientation = HORIZONTAL
        background = Ui.wellBg(ctx)
        val p = ctx.px(3)
        setPadding(p, p, p, p)
        labels.forEachIndexed { i, s ->
            val tv = TextView(ctx).apply {
                text = s
                textSize = 13f
                gravity = Gravity.CENTER
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                minHeight = ctx.px(36)
                setPadding(ctx.px(8), 0, ctx.px(8), 0)
                setOnClickListener { select(i, true) }
            }
            items.add(tv)
            // Each option is as wide as its label (at the selected weight) plus an equal share of the rest
            tv.typeface = MEDIUM
            val natural = ceil(tv.paint.measureText(s)).toInt() + tv.paddingLeft + tv.paddingRight
            addView(tv, LayoutParams(natural, LayoutParams.WRAP_CONTENT, 1f))
        }
        select(selected, false)
    }

    fun select(i: Int, notify: Boolean) {
        selected = i
        items.forEachIndexed { idx, tv ->
            val on = idx == i
            tv.background = if (on) Ui.gradient(ctx, 0xB854AEFF.toInt(), 0xC4226EE0.toInt(), 0x88B2E4FF.toInt(), 8f)
            else Ui.ripple(ctx, null, 8f)
            tv.setTextColor(ctx.col(if (on) R.color.text_primary else R.color.text_secondary))
            tv.typeface = if (on) MEDIUM else Typeface.DEFAULT
        }
        if (notify) onSelect(i)
    }
}

/** How long something takes: the usual lengths, or one typed. */
class DurationPicker(ctx: Context, minutes: Int, onChange: () -> Unit = {}) {
    companion object {
        val USUAL = listOf(15, 25, 45, 60)
        const val PROBLEM = "Set a duration from 5 to 480 min."
        fun valid(text: String): Int? = text.toIntOrNull()?.takeIf { it in 5..480 }
    }

    private var index = USUAL.indexOf(minutes).let { if (it < 0) USUAL.size else it }
    private val custom = LabeledField(ctx, "Minutes", "90", if (minutes in USUAL) "90" else "$minutes", InputType.TYPE_CLASS_NUMBER)
    val view: LinearLayout = Ui.vbox(ctx)

    /** -1 while what is typed is no length. */
    val minutes: Int get() = USUAL.getOrNull(index) ?: valid(custom.value) ?: -1

    init {
        fun show() { custom.view.visibility = if (index == USUAL.size) View.VISIBLE else View.GONE }
        view.addView(Ui.text(ctx, "Duration", TextType.Small, R.color.text_secondary).apply { setPadding(ctx.px(2), 0, 0, ctx.px(6)) })
        view.addView(Segmented(ctx, USUAL.map { "$it" } + "Custom", index) {
            index = it
            custom.error(null)
            show()
            onChange()
        }, Ui.lp().apply { bottomMargin = ctx.px(10) })
        view.addView(custom.view)
        show()
        custom.edit.addTextChangedListener(object : android.text.TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: android.text.Editable?) = onChange()
        })
    }

    /** True when it can be saved; otherwise says what is wrong. */
    fun check(): Boolean {
        custom.error(if (minutes < 0) PROBLEM else null)
        if (minutes < 0) custom.edit.requestFocus()
        return minutes > 0
    }
}

/** A horizontal meter: filled fraction with an optional target tick, or segmented by check-in interval. */
class MeterView(
    ctx: Context,
    private var fraction: Float,
    private var color: Int,
    private val targetFrac: Float = -1f,
    private val usedSec: Long = 0L,
    private val limitSec: Long = 0L,
    private val stepSec: Int = 0
) : View(ctx) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()
    private val fillRect = RectF()
    private val clipPath = Path()

    init {
        minimumHeight = ctx.px(8)
    }

    fun set(f: Float, c: Int) {
        fraction = f
        color = c
        invalidate()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), context.px(8))
    }

    private fun drawSegment(canvas: Canvas, x0: Float, x1: Float, h: Float, fillFrac: Float) {
        val segW = x1 - x0
        if (segW <= 0.5f) return
        val rad = min(h / 2f, segW / 2f)
        paint.color = 0x1FFFFFFF
        r.set(x0, 0f, x1, h)
        canvas.drawRoundRect(r, rad, rad, paint)
        val f = fillFrac.coerceIn(0f, 1f)
        if (f <= 0f) return
        paint.color = color
        if (f >= 0.999f) {
            canvas.drawRoundRect(r, rad, rad, paint)
            return
        }
        val fw = segW * f
        if (fw >= 2f * rad) {
            fillRect.set(x0, 0f, x0 + fw, h)
            canvas.drawRoundRect(fillRect, rad, rad, paint)
        } else if (fw > 0.25f) {
            canvas.save()
            clipPath.reset()
            clipPath.addRoundRect(r, rad, rad, Path.Direction.CW)
            canvas.clipPath(clipPath)
            fillRect.set(x0, 0f, x0 + maxOf(fw, 1.5f), h)
            canvas.drawRoundRect(fillRect, rad, rad, paint)
            canvas.restore()
        }
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0.5f || h <= 0.5f) return

        val segCount = if (limitSec > 0L && stepSec > 0 && stepSec.toLong() < limitSec) {
            val n = ((limitSec + stepSec - 1L) / stepSec).toInt()
            if (n in 2..24) n else 1
        } else {
            1
        }

        if (segCount > 1) {
            val step = stepSec.toLong()
            var gap = context.pxf(4f)
            if (w - gap * (segCount - 1) < segCount * context.pxf(6f)) gap = context.pxf(2f)
            val span = w - gap * (segCount - 1)
            val rem = limitSec - (segCount - 1).toLong() * step
            val minSegW = span * minOf(step, rem).toFloat() / limitSec.toFloat()
            if (span >= segCount * context.pxf(4f) && minSegW >= context.pxf(2.5f)) {
                val used = usedSec.coerceIn(0L, limitSec)
                var x = 0f
                for (i in 0 until segCount) {
                    val s0 = i.toLong() * step
                    val s1 = minOf(limitSec, s0 + step)
                    val rawX1 = if (i + 1 == segCount) w else x + span * (s1 - s0).toFloat() / limitSec.toFloat()
                    val sx0 = if (i == 0) 0f else round(x)
                    val sx1 = if (i + 1 == segCount) w else maxOf(sx0 + 1f, round(rawX1))
                    val fill = ((used - s0).toFloat() / maxOf(1L, s1 - s0).toFloat()).coerceIn(0f, 1f)
                    drawSegment(canvas, sx0, sx1, h, fill)
                    x = rawX1 + gap
                }
                return
            }
        }

        drawSegment(canvas, 0f, w, h, fraction)
        if (targetFrac in 0f..1f) {
            paint.color = 0xCCF6FBFF.toInt()
            val x = w * targetFrac
            canvas.drawRect(x - context.pxf(1f), 0f, x + context.pxf(1f), h, paint)
        }
    }
}

/** A ScrollView that stops growing at a fraction of the screen, for dialog bodies. */
class CappedScrollView(ctx: Context, private val maxFrac: Float) : ScrollView(ctx) {
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        var cap = (resources.displayMetrics.heightPixels * maxFrac).toInt()
        if (MeasureSpec.getMode(heightMeasureSpec) != MeasureSpec.UNSPECIFIED) cap = min(cap, MeasureSpec.getSize(heightMeasureSpec))
        super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(cap, MeasureSpec.AT_MOST))
    }
}

/**
 * The dialog frame every Lucent dialog uses: title, scrolling body, and a footer whose actions
 * sit on the right (Cancel last) with an optional destructive action on the left.
 */
class LucentDialog(val ctx: Context, title: String, titleTrailing: View? = null) {
    companion object {
        /** How many are on screen. */
        var open = 0
            private set
    }

    private var counted = false
    val dialog = Dialog(ctx)
    val body: LinearLayout = Ui.vbox(ctx)
    private val footer: LinearLayout = Ui.hbox(ctx)
    private val footerEnd: LinearLayout = Ui.hbox(ctx)
    private var leading: View? = null
    var onDismiss: (() -> Unit)? = null

    /** Handles Back before the dialog does; true when something else was closed instead. */
    var onBack: (() -> Boolean)? = null

    init {
        val root = Ui.vbox(ctx).apply {
            background = Ui.gradient(ctx, 0xF4142742.toInt(), 0xF40B1729.toInt(), 0x57BAE0FF, 16f)
            setPadding(ctx.px(20), ctx.px(18), ctx.px(20), ctx.px(16))
        }
        val head = Ui.hbox(ctx).apply { minimumHeight = ctx.px(32) }
        head.addView(Ui.text(ctx, title, TextType.H1), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        titleTrailing?.let { head.addView(it, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT)) }
        root.addView(head, Ui.lp().apply { bottomMargin = ctx.px(14) })
        val scroll = CappedScrollView(ctx, 0.62f).apply { addView(body) }
        // Weighted: when the keyboard takes the room, the body shrinks and the footer stays in view
        root.addView(scroll, Ui.lp().apply { weight = 1f })
        footer.addView(Ui.spacer(ctx))
        footer.addView(footerEnd)
        root.addView(footer, Ui.lp().apply { topMargin = ctx.px(14) })
        dialog.setContentView(root)
        dialog.window?.apply {
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            setDimAmount(0.62f)
            // Still the way for a dialog to make room for the keyboard on API 24–29
            @Suppress("DEPRECATION")
            setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        }
        dialog.setOnDismissListener {
            if (counted) open--
            counted = false
            onDismiss?.invoke()
        }
        dialog.setOnKeyListener { _, code, e ->
            code == KeyEvent.KEYCODE_BACK && e.action == KeyEvent.ACTION_DOWN && onBack?.invoke() == true
        }
    }

    fun add(v: View): View {
        body.addView(v)
        return v
    }

    /** Adds a footer action; actions appear left to right in the order added. */
    fun action(label: String, style: Btn = Btn.Neutral, enabled: Boolean = true, onClick: () -> Unit): TextView {
        val b = Ui.button(ctx, label, style, ButtonSize.Regular, enabled, onClick)
        footerEnd.addView(b, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { if (footerEnd.childCount > 0) marginStart = ctx.px(Dims.BTN_GAP) })
        return b
    }

    fun cancel(label: String = "Cancel") = action(label) { dismiss() }

    /** A destructive action on the footer's left, apart from the others. */
    fun leadingAction(label: String, style: Btn = Btn.Destructive, onClick: () -> Unit): TextView {
        leading?.let { footer.removeView(it) }
        val b = Ui.button(ctx, label, style, ButtonSize.Regular, onClick = onClick)
        footer.addView(b, 0, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        leading = b
        return b
    }

    fun clearFooter() {
        footerEnd.removeAllViews()
        leading?.let { footer.removeView(it) }
        leading = null
    }

    fun show() {
        dialog.show()
        if (!counted) open++
        counted = true
        val dm = ctx.resources.displayMetrics
        val w = min(dm.widthPixels - ctx.px(24), ctx.px(560))
        dialog.window?.setLayout(w, ViewGroup.LayoutParams.WRAP_CONTENT)
    }

    fun dismiss() = dialog.dismiss()
}
