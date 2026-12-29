package com.lucent.app.ui

import android.content.ClipboardManager
import android.content.Context
import android.text.Editable
import android.text.InputType
import android.text.TextWatcher
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.R
import com.lucent.app.SessionState

/**
 * The steps of a task, one a line: Next on the keyboard adds a line, an empty line goes away, and a
 * pasted list becomes one step per line. The first step is the 5-minute one.
 */
class StepsEditor(private val ctx: Context, steps: List<String>, private val required: Boolean = true) {
    private companion object { const val MAX = 30 }

    val view: LinearLayout = Ui.vbox(ctx).apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(12) } }
    private val list = Ui.vbox(ctx).apply {
        background = Ui.fieldBg(ctx)
        setPadding(ctx.px(4), ctx.px(4), ctx.px(4), ctx.px(4))
    }
    private val message = Ui.text(ctx, "", TextType.Small, R.color.accent_pink).apply { setPadding(ctx.px(2), ctx.px(4), 0, 0); visibility = View.GONE }
    private val hint = Ui.text(ctx, "", TextType.Small, R.color.text_muted).apply { setPadding(ctx.px(2), ctx.px(4), 0, 0) }
    private val texts = steps.toMutableList()
    private val fields = mutableListOf<EditText>()
    private var filling = false

    init {
        view.addView(Ui.text(ctx, "Steps", TextType.Small, R.color.text_secondary).apply { setPadding(ctx.px(2), 0, 0, ctx.px(6)) })
        view.addView(list)
        view.addView(message)
        view.addView(hint)
        setRequired(required)
        rebuild(-1)
    }

    fun steps(): List<String> = texts.map { it.trim() }.filter { it.isNotEmpty() }

    fun setRequired(on: Boolean) {
        hint.text = if (on) "Only the first is required. Reminders and “5 min” begin with it." else "Optional. Reminders and “5 min” begin with the first one."
    }

    /** Shows [msg] at the list and goes to its first line; null clears it. */
    fun error(msg: String?) {
        message.text = msg.orEmpty()
        message.visibility = if (msg == null) View.GONE else View.VISIBLE
        list.background = Ui.fieldBg(ctx, msg != null)
        if (msg != null) fields.firstOrNull()?.requestFocus()
    }

    /** Draws the lines again, with the cursor at the end of line [focus]. */
    private fun rebuild(focus: Int) {
        if (texts.isEmpty() || (texts.last().isNotBlank() && texts.size < MAX)) texts.add("")
        filling = true
        list.removeAllViews()
        fields.clear()
        texts.forEachIndexed { i, s -> list.addView(line(i, s)) }
        filling = false
        fields.getOrNull(focus)?.let {
            it.requestFocus()
            it.setSelection(it.text.length)
        }
    }

    private fun line(i: Int, s: String): View {
        val row = Ui.hbox(ctx)
        row.addView(Ui.text(ctx, "${i + 1}", TextType.Small, R.color.text_muted).apply { gravity = Gravity.END }, Ui.lp(ctx.px(24)))
        val e = EditText(ctx).apply {
            setText(s)
            hint = if (i == 0) "Something that takes 5 minutes" else "Add a step"
            contentDescription = "Step ${i + 1}"
            textSize = 14.5f
            setTextColor(ctx.col(R.color.text_primary))
            setHintTextColor(ctx.col(R.color.text_muted))
            background = null
            setPadding(ctx.px(10), ctx.px(8), ctx.px(6), ctx.px(8))
            minHeight = ctx.px(44)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
            imeOptions = EditorInfo.IME_ACTION_NEXT
            wrapLongText()
        }
        fields.add(e)
        e.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(t: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun onTextChanged(t: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun afterTextChanged(t: Editable) {
                if (filling) return
                error(null)
                texts[i] = t.toString()
                if (i == texts.size - 1 && t.isNotBlank() && texts.size < MAX) { // typing in the last line opens another
                    texts.add("")
                    list.addView(line(i + 1, ""))
                    controls(i)
                }
            }
        })
        e.setOnEditorActionListener { _, action, key ->
            if (action != EditorInfo.IME_ACTION_NEXT && key?.keyCode != KeyEvent.KEYCODE_ENTER) return@setOnEditorActionListener false
            if (key != null && key.action != KeyEvent.ACTION_DOWN) return@setOnEditorActionListener true
            if (texts[i].isBlank()) return@setOnEditorActionListener false
            if (texts.getOrNull(i + 1)?.isBlank() == true) fields[i + 1].requestFocus()
            else if (texts.size < MAX) { texts.add(i + 1, ""); rebuild(i + 1) }
            true
        }
        e.setOnKeyListener { _, code, ev ->
            if (code == KeyEvent.KEYCODE_DEL && ev.action == KeyEvent.ACTION_DOWN && texts[i].isEmpty() && i > 0) {
                if (i < texts.size - 1) texts.removeAt(i)
                rebuild(i - 1)
                true
            } else false
        }
        pasteAsLines(e) { lines ->
            var to = if (texts[i].isBlank()) { texts.removeAt(i); i } else i + 1
            for (l in lines) if (texts.size < MAX) texts.add(to++, l)
            rebuild(to - 1)
        }
        row.addView(e, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(Ui.hbox(ctx), Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        fillControls(row, i)
        return row
    }

    private fun controls(i: Int) = (list.getChildAt(i) as? LinearLayout)?.let { fillControls(it, i) }

    private fun fillControls(row: LinearLayout, i: Int) {
        val box = row.getChildAt(2) as LinearLayout
        box.removeAllViews()
        if (i == 0) {
            box.addView(Ui.pill(ctx, "First 5 min", ctx.col(R.color.accent_cyan)), Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginEnd = ctx.px(6) })
        } else if (texts[i].isNotBlank()) {
            box.addView(Ui.button(ctx, "↑", Btn.Flat, ButtonSize.Icon) {
                texts.add(i - 1, texts.removeAt(i))
                rebuild(i - 1)
            }.apply { contentDescription = "Move step ${i + 1} up" })
            box.addView(Ui.button(ctx, "×", Btn.Flat, ButtonSize.Icon) {
                texts.removeAt(i)
                rebuild(minOf(i, texts.size - 1))
            }.apply { contentDescription = "Remove step ${i + 1}"; setTextColor(ctx.col(R.color.accent_pink)) })
        }
    }
}

/** Still one line of text (Enter keeps its meaning), shown on as many as it needs. */
private fun EditText.wrapLongText() {
    isSingleLine = true
    setHorizontallyScrolling(false)
    maxLines = Int.MAX_VALUE
}

/** Several lines pasted into a one-line field go to [use]; anything else is pasted as usual. */
fun pasteAsLines(e: EditText, use: (List<String>) -> Unit) {
    e.customInsertionActionModeCallback = null
    e.filters = arrayOf(android.text.InputFilter { source, start, end, _, _, _ ->
        val s = source.subSequence(start, end)
        if (!s.contains('\n')) return@InputFilter null
        val lines = LucentCore.splitList(s.toString())
        if (lines.size > 1) {
            e.post { use(lines) }
            ""
        } else lines.firstOrNull() ?: ""
    })
}

/** The running block's steps: tick them off, or add one for now. Nothing depends on the ticks. */
class ChecklistView(private val ctx: Context, private val changed: () -> Unit) {
    companion object {
        private var draft = "" // outlives a redraw of the page
    }

    val view: LinearLayout = Ui.vbox(ctx)

    fun show(s: SessionState): ChecklistView {
        view.removeAllViews()
        val head = Ui.hbox(ctx).apply { setPadding(0, 0, 0, ctx.px(4)) }
        head.addView(Ui.text(ctx, "Checklist", TextType.SmallBold, R.color.text_secondary), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(Ui.text(ctx, "${s.checklist.count { it.done }} of ${s.checklist.size}", TextType.Small, R.color.text_muted))
        view.addView(head)
        s.checklist.forEachIndexed { i, c ->
            val next = i == s.nextStep
            val row = Ui.hbox(ctx).apply {
                minimumHeight = ctx.px(46)
                setPadding(ctx.px(8), ctx.px(6), ctx.px(8), ctx.px(6))
                background = Ui.ripple(ctx, if (next) Ui.round(ctx, 0x2E5CD4FF, 0, 10f) else null)
                contentDescription = c.text + if (c.done) ", done" else ", not done"
                setOnClickListener {
                    LucentCore.nToggleStep(i)
                    show(LucentCore.session())
                    changed()
                }
            }
            row.addView(TextView(ctx).apply {
                text = if (c.done) "✓" else ""
                textSize = 13f
                gravity = Gravity.CENTER
                setTextColor(ctx.col(R.color.bg_bottom))
                background = Ui.round(ctx, if (c.done) ctx.col(R.color.accent_cyan) else 0, ctx.col(if (c.done || next) R.color.accent_cyan else R.color.text_muted), 6f)
            }, LinearLayout.LayoutParams(ctx.px(22), ctx.px(22)))
            row.addView(Ui.text(ctx, c.text, if (next) TextType.BodyBold else TextType.Body, if (c.done) R.color.text_muted else R.color.text_primary).apply {
                textSize = 15f
                if (c.done) paintFlags = paintFlags or android.graphics.Paint.STRIKE_THRU_TEXT_FLAG
            }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = ctx.px(14) })
            view.addView(row)
        }
        if (s.checklist.size < 30) view.addView(addRow())
        return this
    }

    private fun addRow(): View {
        val row = Ui.hbox(ctx).apply { setPadding(ctx.px(8), 0, ctx.px(8), 0) }
        row.addView(Ui.text(ctx, "+", TextType.Title, R.color.text_muted).apply { gravity = Gravity.CENTER }, Ui.lp(ctx.px(22)))
        val e = EditText(ctx).apply {
            setText(draft)
            hint = "Add a step for now"
            textSize = 15f
            setTextColor(ctx.col(R.color.text_primary))
            setHintTextColor(ctx.col(R.color.text_muted))
            background = null
            minHeight = ctx.px(46)
            setPadding(ctx.px(14), 0, 0, 0)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
            imeOptions = EditorInfo.IME_ACTION_DONE
            wrapLongText()
        }
        fun add(lines: List<String>) {
            if (lines.isEmpty()) return
            lines.forEach { LucentCore.nAddStep(it) }
            draft = ""
            show(LucentCore.session())
            changed()
        }
        e.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(t: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun onTextChanged(t: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun afterTextChanged(t: Editable) { draft = t.toString() }
        })
        e.setOnEditorActionListener { _, action, key ->
            if (action == EditorInfo.IME_ACTION_DONE || key?.keyCode == KeyEvent.KEYCODE_ENTER) { add(listOf(e.text.toString().trim()).filter { it.isNotEmpty() }); true } else false
        }
        pasteAsLines(e) { add(it) }
        row.addView(e, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        return row
    }
}

/** Steps to read. */
object StepLines {
    fun view(ctx: Context, steps: List<String>): LinearLayout = Ui.vbox(ctx).apply {
        steps.forEachIndexed { i, s ->
            val row = Ui.hbox(ctx).apply { gravity = Gravity.TOP; setPadding(0, ctx.px(3), 0, ctx.px(3)) }
            row.addView(Ui.text(ctx, "${i + 1}", TextType.Small, R.color.text_muted).apply { gravity = Gravity.END }, Ui.lp(ctx.px(18)))
            row.addView(Ui.text(ctx, s, TextType.Body, R.color.text_secondary),
                Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = ctx.px(10) })
            addView(row)
        }
    }
}
