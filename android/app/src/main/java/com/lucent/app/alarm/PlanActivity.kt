package com.lucent.app.alarm

import android.app.Activity
import android.app.TimePickerDialog
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PlanItem
import com.lucent.app.R
import com.lucent.app.ui.Btn
import com.lucent.app.ui.ButtonSize
import com.lucent.app.ui.CaptureView
import com.lucent.app.ui.Dims
import com.lucent.app.ui.DurationPicker
import com.lucent.app.ui.LabeledField
import com.lucent.app.ui.LucentDialog
import com.lucent.app.ui.Segmented
import com.lucent.app.ui.TextType
import com.lucent.app.ui.Ui
import com.lucent.app.ui.col
import com.lucent.app.ui.px
import org.json.JSONObject

/**
 * Plan Today: up to three things, each with a time. Opened over everything when the day is first
 * used ([EXTRA_COVER]), or on request. Home always works; an unanswered plan comes back later.
 */
class PlanActivity : Activity() {
    companion object {
        const val EXTRA_COVER = "cover"
        const val EXTRA_PICK = "pick"
        private const val MAX_PICKS = 3
    }

    private class Pick(val id: String, var minutes: Int, var at: Long)

    private val handler = Handler(Looper.getMainLooper())
    private var cover = false
    private val picks = mutableListOf<Pick>()
    private var message = ""
    private lateinit var list: LinearLayout
    private lateinit var footer: LinearLayout
    private lateinit var messageView: TextView
    private lateinit var dateView: TextView
    private var stepField: LabeledField? = null
    private var stepId = ""

    private val eachMinute = object : Runnable {
        override fun run() {
            if (stepField?.value.isNullOrEmpty()) fill() // the times move on with the clock
            handler.postDelayed(this, 60_000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        LucentCore.ensureInit(this)
        if (!LucentCore.dbInitialized) {
            finish()
            return
        }
        cover = intent.getBooleanExtra(EXTRA_COVER, false)
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE or WindowManager.LayoutParams.SOFT_INPUT_STATE_HIDDEN)
        savedInstanceState?.getString("picks")?.lines()?.forEach { l ->
            val f = l.split('\t')
            if (f.size == 3) picks.add(Pick(f[0], f[1].toIntOrNull() ?: 25, f[2].toLongOrNull() ?: 0))
        }
        setContentView(shell())
        val wanted = intent.getStringExtra(EXTRA_PICK).orEmpty()
        if (wanted.isNotEmpty() && picks.none { it.id == wanted }) toggle(wanted) else fill()
        if (cover && savedInstanceState == null && !LucentCore.qaMode) PadAudioPlayer.play(LucentCore.tuning)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        cover = cover || intent.getBooleanExtra(EXTRA_COVER, false)
        val wanted = intent.getStringExtra(EXTRA_PICK).orEmpty()
        if (wanted.isNotEmpty() && picks.none { it.id == wanted }) toggle(wanted) else fill()
    }

    override fun onSaveInstanceState(out: Bundle) {
        super.onSaveInstanceState(out)
        out.putString("picks", encoded())
    }

    override fun onResume() {
        super.onResume()
        Prompts.planVisible = true
        handler.removeCallbacks(eachMinute)
        handler.post(eachMinute)
    }

    override fun onPause() {
        super.onPause()
        Prompts.planVisible = false
        if (cover && !isFinishing) Prompts.planLeft()
        handler.removeCallbacks(eachMinute)
    }

    private fun encoded() = picks.joinToString("\n") { "${it.id}\t${it.minutes}\t${it.at}" }

    private fun shell(): View {
        val ctx = this
        val root = Ui.vbox(ctx).apply {
            setBackgroundResource(R.drawable.bg_stage)
            fitsSystemWindows = true
        }
        val (scroll, content) = Ui.page(ctx)
        val head = Ui.hbox(ctx)
        head.addView(Ui.text(ctx, "Plan Today", TextType.H1), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        dateView = Ui.text(ctx, "", TextType.Small, R.color.text_muted)
        head.addView(dateView)
        content.addView(head)
        content.addView(Ui.text(ctx, "Choose up to three things. Each becomes a block with a time.", TextType.Small, R.color.text_secondary)
            .apply { setPadding(0, px(4), 0, px(14)) })
        content.addView(CaptureView(ctx) { id ->
            if (picks.size < MAX_PICKS) toggle(id) else fill()
        }.view)
        list = Ui.vbox(ctx)
        content.addView(list, Ui.lp().apply { topMargin = px(12) })
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        val bottom = Ui.vbox(ctx).apply { setPadding(px(Dims.PAGE), px(10), px(Dims.PAGE), px(12)) }
        messageView = Ui.inlineMessage(ctx, "", R.color.accent_amber)
        bottom.addView(messageView)
        footer = Ui.vbox(ctx)
        bottom.addView(footer)
        root.addView(View(ctx).apply { setBackgroundColor(col(R.color.divider)) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, px(1)))
        root.addView(bottom)
        return root
    }

    private fun toggle(id: String) {
        message = ""
        val on = picks.find { it.id == id }
        if (on != null) picks.remove(on)
        else if (picks.size >= MAX_PICKS) message = "Three is enough for one day. Unselect one first."
        else LucentCore.todo().first.find { it.id == id }?.let { picks.add(Pick(id, it.minutes.coerceIn(5, 480), 0)) }
        fill()
    }

    private fun fill() {
        val ctx = this
        val v = JSONObject(LucentCore.nPlanView(encoded()))
        val items = PlanItem.list(v.optJSONArray("items"))
        picks.removeAll { p -> items.none { it.id == p.id } }
        dateView.text = v.optString("date")
        messageView.text = message
        messageView.visibility = if (message.isEmpty()) View.GONE else View.VISIBLE
        val times = v.optJSONArray("picks")
        for (i in picks.indices) picks[i].at = times?.optJSONObject(i)?.optLong("at") ?: 0

        list.removeAllViews()
        stepField = null
        stepId = picks.firstOrNull { p -> items.first { it.id == p.id }.step.isEmpty() }?.id.orEmpty()
        if (items.isNotEmpty()) list.addView(Ui.text(ctx, "To Do", TextType.H2).apply { setPadding(0, 0, 0, px(8)) })
        for (it in items) list.addView(row(it, times))
        val today = v.optJSONArray("today")
        val planned = today?.length() ?: 0
        if (planned > 0) {
            list.addView(Ui.text(ctx, "Already Planned", TextType.H2).apply { setPadding(0, px(10), 0, px(6)) })
            for (i in 0 until planned) {
                val b = today!!.getJSONObject(i)
                val line = Ui.hbox(ctx).apply { setPadding(px(12), px(6), px(12), px(6)) }
                line.addView(Ui.text(ctx, b.optString("time"), TextType.Small, R.color.text_muted), Ui.lp(px(52)))
                line.addView(Ui.line(ctx, b.optString("title"), TextType.Body, R.color.text_secondary), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
                line.addView(Ui.text(ctx, if (b.optBoolean("missed")) "Missed" else Ui.durText(b.optInt("minutes")), TextType.Small,
                    if (b.optBoolean("missed")) R.color.accent_amber else R.color.text_muted))
                list.addView(line)
            }
        }
        if (items.isEmpty() && planned == 0) list.addView(Ui.placeholder(ctx, "Nothing is waiting", "Add one thing above to begin."))

        val ready = picks.isNotEmpty() || planned > 0
        footer.removeAllViews()
        val main = Ui.hbox(ctx)
        main.addView(Ui.button(ctx, "Save Plan", Btn.Neutral, ButtonSize.Regular, ready) { commit(false) }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        main.addView(Ui.button(ctx, if (picks.isNotEmpty() || !ready) "Start First Block" else "Start Next Block", Btn.Primary, ButtonSize.Regular, ready) { commit(true) },
            Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.4f).apply { marginStart = px(8) })
        footer.addView(main)
        val leave = mutableListOf<View>()
        if (cover) {
            val left = v.optInt("days_left")
            leave.add(Ui.button(ctx, "Day Off", Btn.Neutral, ButtonSize.Compact, left > 0) {
                if (LucentCore.nDayOff()) done()
            })
            if (v.optInt("later_left") > 0) leave.add(Ui.button(ctx, "In 30 Minutes") {
                LucentCore.nPlanLater()
                done()
            })
            val note = Ui.text(ctx, if (left > 0) Ui.count(left, "day off left", "days off left") else v.optString("days_next"), TextType.Small, R.color.text_muted)
            val second = Ui.hbox(ctx)
            leave.forEachIndexed { i, b -> second.addView(b, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { if (i > 0) marginStart = px(8) }) }
            second.addView(note, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = px(10) })
            footer.addView(second, Ui.lp().apply { topMargin = px(8) })
        } else {
            footer.addView(Ui.button(ctx, "Cancel") { finish() }, Ui.lp().apply { topMargin = px(8) })
        }
    }

    private fun row(it: PlanItem, times: org.json.JSONArray?): View {
        val ctx = this
        val nth = picks.indexOfFirst { p -> p.id == it.id }
        val on = nth >= 0
        val box = Ui.vbox(ctx).apply {
            background = Ui.ripple(ctx, if (on) Ui.round(ctx, 0x2E5CD4FF, 0x665CD4FF, Dims.RADIUS) else Ui.wellBg(ctx))
            setPadding(px(12), px(10), px(8), px(10))
            layoutParams = Ui.lp().apply { bottomMargin = px(Dims.ROW_GAP) }
            setOnClickListener { _ -> toggle(it.id) }
            contentDescription = it.title + if (on) ", chosen" else ""
        }
        val top = Ui.hbox(ctx)
        top.addView(TextView(ctx).apply { // the order things were chosen in
            text = if (on) "${nth + 1}" else ""
            textSize = 12f
            gravity = android.view.Gravity.CENTER
            setTextColor(col(R.color.bg_bottom))
            background = if (on) Ui.round(ctx, col(R.color.accent_cyan), 0, 12f) else Ui.round(ctx, 0, col(R.color.text_muted), 12f)
        }, LinearLayout.LayoutParams(px(24), px(24)))
        val texts = Ui.vbox(ctx)
        texts.addView(Ui.line(ctx, it.title, TextType.BodyBold))
        val sub = Ui.hbox(ctx)
        sub.addView(Ui.text(ctx, it.note, TextType.Small, if (it.due.isEmpty()) R.color.text_muted else R.color.accent_amber))
        if (it.id != stepId) sub.addView(Ui.line(ctx, it.step.ifEmpty { "No first step yet" }, TextType.Small, R.color.text_muted),
            Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = px(10) })
        texts.addView(sub)
        top.addView(texts, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = px(12) })
        top.addView(Ui.button(ctx, "×", Btn.Flat, ButtonSize.Icon) { drop(it) }.apply { contentDescription = "Delete ${it.title}" })
        box.addView(top)
        if (!on) return box

        val p = picks[nth]
        val controls = Ui.hbox(ctx)
        controls.addView(Ui.button(ctx, times?.optJSONObject(nth)?.optString("time").orEmpty(), Btn.Neutral) {
            val c = java.util.Calendar.getInstance().apply { timeInMillis = (times?.optJSONObject(nth)?.optLong("slot") ?: 0) * 1000 }
            TimePickerDialog(ctx, { _, h, m -> p.at = LucentCore.nNextAt(h * 60 + m); fill() },
                c.get(java.util.Calendar.HOUR_OF_DAY), c.get(java.util.Calendar.MINUTE), true).show()
        }.apply { contentDescription = "Start time" })
        val usual = DurationPicker.USUAL
        val at = usual.indexOf(p.minutes).let { i -> if (i < 0) usual.size else i }
        controls.addView(Segmented(ctx, usual.map { m -> "$m" } + (if (at == usual.size) "${p.minutes} min" else "Custom"), at) { i ->
            if (i < usual.size) { p.minutes = usual[i]; fill() } else askLength(p)
        }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = px(8) })
        box.addView(controls, Ui.lp().apply { topMargin = px(8) })
        if (it.id == stepId) {
            val f = LabeledField(ctx, "First 5-minute step", "Open the document and write the title")
            stepField = f
            box.addView(f.view, Ui.lp().apply { topMargin = px(10); bottomMargin = px(8) })
            box.addView(Ui.button(ctx, "Set Step") { saveStep() })
        }
        return box
    }

    /** Any other length, for today only: what is saved with the item stays. */
    private fun askLength(p: Pick) {
        val dlg = LucentDialog(this, "Duration")
        val f = LabeledField(this, "Minutes", "90", "${p.minutes}", android.text.InputType.TYPE_CLASS_NUMBER)
        dlg.add(f.view)
        dlg.action("Set Duration", Btn.Primary) {
            val m = DurationPicker.valid(f.value)
            if (m == null) f.error(DurationPicker.PROBLEM)
            else { p.minutes = m; dlg.dismiss() }
        }
        dlg.cancel()
        dlg.onDismiss = { if (!isFinishing) fill() }
        dlg.show()
        f.edit.requestFocus()
        f.edit.selectAll()
    }

    private fun saveStep(): Boolean {
        val f = stepField ?: return false
        if (f.value.isEmpty()) {
            f.error("Write the first 5-minute step.")
            f.edit.requestFocus()
            return false
        }
        val ok = LucentCore.nSetStep(stepId, f.value)
        fill()
        return ok
    }

    private fun drop(it: PlanItem) {
        if (it.isTask) LucentCore.nDeleteTask(it.id) else LucentCore.nDeleteShelf(it.id)
        message = "${it.title} deleted. Tap here to undo."
        fill()
        messageView.setOnClickListener {
            messageView.setOnClickListener(null)
            LucentCore.nUndo()
            message = ""
            fill()
        }
    }

    private fun commit(start: Boolean) {
        while (stepField != null) if (!saveStep()) return
        val r = JSONObject(LucentCore.nPlanCommit(encoded(), start))
        if (!r.optBoolean("ok")) {
            message = r.optString("message")
            fill()
            return
        }
        done()
        if (r.optString("launch").isNotEmpty()) IntentLauncher.launch(this, r.optString("launch"))
        else if (r.optString("message").isNotEmpty()) android.widget.Toast.makeText(applicationContext, r.optString("message"), android.widget.Toast.LENGTH_LONG).show()
    }

    /** The plan was answered. */
    private fun done() {
        cover = false
        Prompts.planAnswered(applicationContext)
        ExactAlarmScheduler.syncAll(applicationContext)
        finish()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (!cover) @Suppress("DEPRECATION") super.onBackPressed()
        // Over the whole screen it is answered with a button; Home still works
    }
}
