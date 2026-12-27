package com.lucent.app.ui

import android.app.DatePickerDialog
import android.app.TimePickerDialog
import android.text.Editable
import android.text.InputType
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.MatchRules
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PadTuning
import com.lucent.app.R
import com.lucent.app.RepeatRule
import com.lucent.app.TaskItem
import org.json.JSONObject

/** New Block / Edit Block: the desktop composer, field for field. */
class BlockComposer private constructor(
    private val host: MainActivity,
    private val task: TaskItem?,
    presetDay: String?,
    presetStart: Int?
) {
    companion object {
        private val DURATIONS = intArrayOf(15, 25, 45, 60)
        private val STRICT_SUMMARY = listOf(
            "Topmost reminder, warm pad chime, and 1-click open. No blocking.",
            "Topmost reminder and contextual app & site guard during the block.",
            "App & site guard with no pausing. Only Emergency Exit ends it early."
        )
        private val STRICT_FEATURES = listOf(
            "Topmost reminder & warm pad chime",
            "1-click target open & 5-minute start",
            "Contextual app & site guard",
            "No pausing or finishing early"
        )
        private val MONDAY_FIRST = intArrayOf(1, 2, 3, 4, 5, 6, 0)

        fun open(host: MainActivity, task: TaskItem?, day: String? = null, start: Int? = null) =
            BlockComposer(host, task, day, start).show()
    }

    private val ctx = host
    private val editing = task != null
    private val dlg = LucentDialog(ctx, if (editing) "Edit Block" else "New Block")

    // State
    private var startMin: Int
    private var durIndex: Int // 0..3 preset, 4 custom
    private var firstDay: String
    private var dateChanged = false
    private var repKind: Int
    private var unit: Int
    private var weekdays: Int
    private var monthly: Int
    private var endKind: Int
    private var until: String
    private var bucket: Int
    private var strict: Int
    private val pad: PadTuning
    private var ruleError = false

    // Views
    private val titleF: LabeledField
    private val customDurF: LabeledField
    private val everyF: LabeledField
    private val countF: LabeledField
    private val tinyF: LabeledField
    private val launchF: LabeledField
    private val allowed: RulesEditor
    private val customBox = Ui.vbox(ctx)
    private val weekdayRow = Ui.hbox(ctx)
    private val monthlyHolder = Ui.vbox(ctx)
    private val endsBox = Ui.vbox(ctx)
    private val untilBtn: TextView
    private val dateLabel: TextView
    private val dateBtn: TextView
    private val startBtn: TextView
    private val hintText: TextView
    private val nextText: TextView
    private val overlapText: TextView
    private val endsText: TextView
    private val strictSummary: TextView
    private val featureBox = Ui.vbox(ctx)
    private val moreBox = Ui.vbox(ctx)
    private val allowedHolder = Ui.vbox(ctx)
    private val soundLabel: TextView
    private lateinit var strictSeg: Segmented

    init {
        val today = Days.today()
        if (task != null) {
            startMin = Ui.parseHhmm(task.startTime).coerceAtLeast(0)
            durIndex = DURATIONS.indexOf(task.dur).let { if (it < 0) 4 else it }
            firstDay = task.firstDay.ifEmpty { today }
            val r = task.rule
            val everyDay = r.interval == 1 && (r.freq == 1 || (r.freq == 2 && (r.weekdays and 0x7F) == 0x7F))
            repKind = when {
                r.freq == 0 -> 0
                everyDay -> 1
                r.freq == 2 && r.interval == 1 && (r.weekdays and 0x7F) == 0x3E -> 2
                else -> 3
            }
            unit = when (r.freq) { 1 -> 0; 3 -> 2; else -> 1 }
            weekdays = if (r.freq == 2 && (r.weekdays and 0x7F) != 0) r.weekdays and 0x7F else 1 shl Days.weekday(firstDay)
            monthly = r.monthly
            endKind = r.end
            until = r.until.ifEmpty { Days.add(firstDay, 28) }
            bucket = task.bucket.coerceIn(0, 2)
            strict = if (task.strict == 4) 1 else task.strict.coerceIn(1, 3)
            pad = task.pad.copy()
        } else {
            val nowM = Days.nowMinute()
            startMin = presetStart ?: (((nowM / 30) + 1) * 30).coerceAtMost(23 * 60 + 30)
            durIndex = 1
            // A day gone by is only kept when a time on it was picked; a new block there never rings
            firstDay = presetDay?.takeIf { it >= today || presetStart != null } ?: today
            repKind = 0
            unit = 1
            weekdays = 1 shl Days.weekday(firstDay)
            monthly = 0
            endKind = 0
            until = Days.add(firstDay, 28)
            bucket = 0
            strict = 2
            pad = LucentCore.tuning.copy(seed = LucentCore.randomSeed())
        }

        titleF = LabeledField(ctx, "Title", "Study Physics, Ch. 4", task?.title ?: "")
        dlg.add(titleF.view)

        // Repeat
        dlg.add(label("Repeat"))
        dlg.add(Segmented(ctx, listOf("Once", "Daily", "Weekdays", "Custom"), repKind) { setRepeatKind(it) }.withGap())
        everyF = LabeledField(ctx, null, "1", task?.rule?.interval?.toString() ?: "1", InputType.TYPE_CLASS_NUMBER)
        everyF.view.layoutParams = Ui.lp(ctx.px(64)).apply { bottomMargin = 0 }
        val everyRow = Ui.hbox(ctx)
        everyRow.addView(Ui.text(ctx, "Every", TextType.Body, R.color.text_secondary), Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginEnd = ctx.px(10) })
        everyRow.addView(everyF.view)
        everyRow.addView(Segmented(ctx, listOf("Days", "Weeks", "Months"), unit) { unit = it; update() },
            Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = ctx.px(10) })
        customBox.addView(everyRow, Ui.lp().apply { bottomMargin = ctx.px(10) })
        MONDAY_FIRST.forEach { wd ->
            val chip = TextView(ctx).apply {
                text = Days.WEEKDAY_SHORT[wd].take(2)
                textSize = 13f
                gravity = Gravity.CENTER
                setOnClickListener {
                    val bit = 1 shl wd
                    weekdays = if ((weekdays and bit) != 0 && Integer.bitCount(weekdays) > 1) weekdays and bit.inv() else weekdays or bit
                    update()
                }
                contentDescription = Days.WEEKDAY_SHORT[wd]
            }
            weekdayRow.addView(chip, Ui.lp(0, ctx.px(40), 1f).apply { marginEnd = ctx.px(4) })
        }
        customBox.addView(weekdayRow, Ui.lp().apply { bottomMargin = ctx.px(10) })
        customBox.addView(monthlyHolder, Ui.lp().apply { bottomMargin = ctx.px(10) })
        dlg.add(customBox)

        // Date / first day, and how a repeat ends
        val dateRow = Ui.hbox(ctx)
        dateLabel = Ui.text(ctx, "Date", TextType.Body, R.color.text_secondary)
        dateRow.addView(dateLabel, Ui.lp(ctx.px(88)))
        dateBtn = pickerButton { pickDate(firstDay) { firstDay = it; dateChanged = true; update() } }
        dateRow.addView(dateBtn, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        dlg.add(dateRow.apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(10) } })

        val endsRow = Ui.hbox(ctx)
        endsRow.addView(Ui.text(ctx, "Ends", TextType.Body, R.color.text_secondary), Ui.lp(ctx.px(88)))
        endsRow.addView(Segmented(ctx, listOf("Never", "On Date", "After"), endKind) { endKind = it; update() }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        endsBox.addView(endsRow, Ui.lp().apply { bottomMargin = ctx.px(8) })
        untilBtn = pickerButton { pickDate(until) { until = it; update() } }
        endsBox.addView(untilBtn, Ui.lp().apply { marginStart = ctx.px(88); bottomMargin = ctx.px(8) })
        countF = LabeledField(ctx, null, "10", (task?.rule?.count?.takeIf { it > 0 } ?: 10).toString(), InputType.TYPE_CLASS_NUMBER)
        val countRow = Ui.hbox(ctx)
        countRow.addView(countF.view, Ui.lp(ctx.px(72)).apply { bottomMargin = 0 })
        countRow.addView(Ui.text(ctx, "times", TextType.Body, R.color.text_secondary), Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(10) })
        endsBox.addView(countRow, Ui.lp().apply { marginStart = ctx.px(88); bottomMargin = ctx.px(8) })
        dlg.add(endsBox)

        hintText = Ui.text(ctx, "", TextType.Small, R.color.text_secondary)
        nextText = Ui.text(ctx, "", TextType.Small, R.color.text_muted)
        dlg.add(hintText)
        dlg.add(nextText.apply { setPadding(0, ctx.px(2), 0, ctx.px(10)) })

        // Start and duration
        val startRow = Ui.hbox(ctx)
        startRow.addView(Ui.text(ctx, "Start", TextType.Body, R.color.text_secondary), Ui.lp(ctx.px(88)))
        startBtn = pickerButton {
            TimePickerDialog(ctx, { _, h, m -> startMin = h * 60 + m; update() }, startMin / 60, startMin % 60, true).show()
        }
        startRow.addView(startBtn, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        dlg.add(startRow.apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(10) } })
        dlg.add(label("Duration"))
        dlg.add(Segmented(ctx, listOf("15", "25", "45", "60", "Custom"), durIndex) { durIndex = it; update() }.withGap())
        customDurF = LabeledField(ctx, "Minutes", "90", task?.dur?.toString() ?: "90", InputType.TYPE_CLASS_NUMBER)
        dlg.add(customDurF.view)
        endsText = Ui.text(ctx, "", TextType.Small, R.color.text_muted)
        dlg.add(endsText)
        overlapText = Ui.text(ctx, "", TextType.Small, R.color.accent_amber).apply { setPadding(0, ctx.px(4), 0, 0) }
        dlg.add(overlapText)

        // Category and strictness
        dlg.add(Ui.gapTop(label("Category"), ctx, 12))
        dlg.add(Segmented(ctx, listOf("Work", "Hobby", "Fun"), bucket) {
            // A new block follows its category's usual strictness until the user picks one
            val followDefault = !editing && strict == (if (bucket == 0) 2 else 1)
            bucket = it
            if (followDefault) { strict = if (it == 0) 2 else 1; strictSeg.select(strict - 1, false) }
            update()
        }.withGap())
        val strictHead = Ui.hbox(ctx)
        strictHead.addView(Ui.text(ctx, "Strictness", TextType.Small, R.color.text_secondary), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        strictHead.addView(Ui.button(ctx, "?", Btn.Flat, ButtonSize.Icon) {
            featureBox.visibility = if (featureBox.visibility == View.VISIBLE) View.GONE else View.VISIBLE
        }.apply { contentDescription = "What each strictness does" })
        dlg.add(strictHead)
        strictSeg = Segmented(ctx, listOf("Gentle", "Focused", "Lockdown"), strict - 1) { strict = it + 1; update() }
        dlg.add(strictSeg)
        strictSummary = Ui.text(ctx, "", TextType.Small, R.color.text_muted).apply { setPadding(0, ctx.px(6), 0, ctx.px(6)) }
        dlg.add(strictSummary)
        featureBox.background = Ui.wellBg(ctx)
        featureBox.setPadding(ctx.px(12), ctx.px(10), ctx.px(12), ctx.px(4))
        featureBox.visibility = View.GONE
        dlg.add(featureBox.apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(10) } })

        tinyF = LabeledField(ctx, "First 5-minute step", "Open the chapter and read one page", task?.tiny?.takeIf { it != "Start for 5 minutes" } ?: "")
        dlg.add(Ui.gapTop(tinyF.view, ctx, 6))

        // More options: what it opens, what it allows, how it sounds
        launchF = LabeledField(ctx, "Opens", "https://… or an app package", task?.launch ?: "",
            InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI)
        allowed = RulesEditor(host, task?.allowed ?: MatchRules(), RulesEditor.Mode.Whitelist)
        moreBox.addView(launchF.view)
        allowedHolder.addView(allowed.view)
        dlg.onBack = allowed::closeSuggestions
        moreBox.addView(allowedHolder)
        moreBox.addView(label("Reminder sound"))
        moreBox.addView(Segmented(ctx, LucentCore.TIMBRES, pad.timbre) { pad.timbre = it; update(); PadAudioPlayer.play(pad) }.withGap())
        val soundRow = Ui.hbox(ctx)
        soundLabel = Ui.text(ctx, "", TextType.Small, R.color.text_muted)
        soundRow.addView(soundLabel, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        soundRow.addView(Ui.button(ctx, "♪ Preview") { PadAudioPlayer.play(pad) })
        soundRow.addView(Ui.gapStart(Ui.button(ctx, "Tune…") { Dialogs.tune(host, pad, "Reminder Sound") { update() } }, ctx, Dims.BTN_GAP))
        moreBox.addView(soundRow)
        val moreOpen = task != null && (task.launch.isNotEmpty() || !task.allowed.isEmpty || task.pad.tuned)
        moreBox.visibility = if (moreOpen) View.VISIBLE else View.GONE
        val moreBtn = Ui.button(ctx, if (moreOpen) "Fewer Options" else "More Options…", Btn.Flat) {}
        moreBtn.setOnClickListener {
            val open = moreBox.visibility != View.VISIBLE
            moreBox.visibility = if (open) View.VISIBLE else View.GONE
            moreBtn.text = if (open) "Fewer Options" else "More Options…"
        }
        dlg.add(Ui.buttonRow(ctx, listOf(moreBtn)))
        dlg.add(moreBox)

        val watcher = object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) = update()
        }
        everyF.edit.addTextChangedListener(watcher)
        countF.edit.addTextChangedListener(watcher)
        customDurF.edit.addTextChangedListener(watcher)

        // Footer
        if (task != null) {
            dlg.leadingAction("Delete") {
                dlg.dismiss()
                LucentCore.nDeleteTask(task.id)
                host.deleted("${task.title} deleted")
            }
        }
        dlg.action(if (editing) "Save Changes" else "Save Block", Btn.Primary) { save() }
        dlg.cancel()
        update()
    }

    private fun Segmented.withGap(): Segmented {
        layoutParams = Ui.lp().apply { bottomMargin = ctx.px(10) }
        return this
    }

    private fun label(s: String): TextView =
        Ui.text(ctx, s, TextType.Small, R.color.text_secondary).apply { setPadding(ctx.px(2), 0, 0, ctx.px(6)) }

    private fun pickerButton(onClick: () -> Unit): TextView = TextView(ctx).apply {
        textSize = 14.5f
        setTextColor(ctx.col(R.color.text_primary))
        background = Ui.ripple(ctx, Ui.fieldBg(ctx))
        gravity = Gravity.CENTER_VERTICAL
        minHeight = ctx.px(44)
        setPadding(ctx.px(12), 0, ctx.px(12), 0)
        setOnClickListener { onClick() }
    }

    private fun pickDate(key: String, onPick: (String) -> Unit) {
        val (y, m, d) = Days.ymd(key)
        DatePickerDialog(ctx, { _, yy, mm, dd -> onPick(Days.of(yy, mm, dd)) }, y, m, d).show()
    }

    private fun setRepeatKind(kind: Int) {
        if (kind == 3 && repKind != 3) {
            // Custom starts from what was chosen, so switching never loses the rhythm
            when (repKind) {
                1 -> { unit = 0; everyF.edit.setText("1") }
                2 -> { unit = 1; everyF.edit.setText("1"); weekdays = 0x3E }
                else -> { unit = 1; everyF.edit.setText("1"); weekdays = 1 shl Days.weekday(firstDay) }
            }
            rebuildCustomUnit()
        }
        repKind = kind
        update()
    }

    private fun rebuildCustomUnit() {
        // The unit segmented sits in the "Every" row; keep it in step after Custom is seeded
        val row = customBox.getChildAt(0) as? LinearLayout ?: return
        (row.getChildAt(2) as? Segmented)?.select(unit, false)
    }

    private fun every(): Int = everyF.value.toIntOrNull()?.coerceIn(1, 99) ?: 1

    private fun rule(): RepeatRule {
        var r = when (repKind) {
            0 -> return RepeatRule()
            1 -> RepeatRule(freq = 1)
            2 -> RepeatRule(freq = 2, weekdays = 0x3E)
            else -> when (unit) {
                0 -> RepeatRule(freq = 1, interval = every())
                1 -> RepeatRule(freq = 2, interval = every(), weekdays = weekdays and 0x7F)
                else -> RepeatRule(freq = 3, interval = every(), monthly = monthly)
            }
        }
        if (endKind == 1) r = r.copy(end = 1, until = until)
        else if (endKind == 2) r = r.copy(end = 2, count = countF.value.toIntOrNull()?.coerceIn(1, 999) ?: 10)
        return r
    }

    private fun duration(): Int =
        if (durIndex < 4) DURATIONS[durIndex] else (customDurF.value.toIntOrNull()?.takeIf { it in 5..480 } ?: -1)

    private fun update() {
        val repeating = repKind != 0
        customBox.visibility = if (repKind == 3) View.VISIBLE else View.GONE
        weekdayRow.visibility = if (repKind == 3 && unit == 1) View.VISIBLE else View.GONE
        monthlyHolder.visibility = if (repKind == 3 && unit == 2) View.VISIBLE else View.GONE
        endsBox.visibility = if (repeating) View.VISIBLE else View.GONE
        untilBtn.visibility = if (repeating && endKind == 1) View.VISIBLE else View.GONE
        (countF.view.parent as View).visibility = if (repeating && endKind == 2) View.VISIBLE else View.GONE
        customDurF.view.visibility = if (durIndex == 4) View.VISIBLE else View.GONE
        dateLabel.text = if (repeating) "First day" else "Date"
        startBtn.text = Ui.hhmm(startMin)

        for (i in 0 until weekdayRow.childCount) {
            val chip = weekdayRow.getChildAt(i) as TextView
            val on = (weekdays and (1 shl MONDAY_FIRST[i])) != 0
            chip.background = if (on) Ui.round(ctx, 0xB8338EF0.toInt(), 0x88B2E4FF.toInt(), 20f) else Ui.ripple(ctx, Ui.wellBg(ctx), 20f)
            chip.setTextColor(ctx.col(if (on) R.color.text_primary else R.color.text_secondary))
        }

        val dur = duration()
        val hints = JSONObject(LucentCore.nComposerHints(JSONObject()
            .put("rule", rule().toJson()).put("first_day", firstDay).put("start", startMin)
            .put("dur", dur).put("editing_id", task?.id ?: "").toString()))
        dateBtn.text = hints.optString("first_label")
        untilBtn.text = hints.optString("until_label").ifEmpty { until }
        ruleError = hints.optBoolean("rule_error")
        hintText.text = hints.optString("summary")
        hintText.setTextColor(ctx.col(if (ruleError) R.color.accent_pink else R.color.text_secondary))
        hintText.visibility = if (repeating && hintText.text.isNotEmpty()) View.VISIBLE else View.GONE
        nextText.text = hints.optString("next")
        nextText.visibility = if (repeating && !ruleError && nextText.text.isNotEmpty()) View.VISIBLE else View.GONE
        overlapText.text = hints.optString("overlap")
        overlapText.visibility = if (overlapText.text.isNotEmpty()) View.VISIBLE else View.GONE

        // Monthly options for the first day (Day 18 / Third Friday / Last Friday)
        monthlyHolder.removeAllViews()
        val opts = hints.optJSONArray("monthly")
        if (opts != null && repKind == 3 && unit == 2) {
            val labels = (0 until opts.length()).map { opts.getJSONObject(it).optString("label") }
            val avail = (0 until opts.length()).map { opts.getJSONObject(it).optBoolean("available") }
            if (!avail.getOrElse(monthly) { false }) monthly = 0
            val seg = Segmented(ctx, labels, monthly) { monthly = it; update() }
            avail.forEachIndexed { i, ok -> if (!ok) Ui.setEnabled(seg.getChildAt(i), false) }
            monthlyHolder.addView(seg)
        }

        endsText.text = if (dur > 0) {
            val end = startMin + dur
            val today = Days.today()
            val once = repKind == 0 && !editing
            val passed = once && firstDay == today && startMin <= Days.nowMinute()
            buildString {
                append("Ends ${Ui.hhmm(end)}")
                if (end >= 1440) append(" (the next day)")
                if (passed) append(". ${Ui.hhmm(startMin)} has already passed today.")
                if (once && firstDay < today) append(". That date has passed, so no reminder will ring.")
            }
        } else ""
        val driftOnly = strict == 2 && bucket != 0 // Focused judges everything in Work blocks only
        strictSummary.text = if (driftOnly) "Topmost reminder. Blocks Mindless Drift: short videos & social feeds." else STRICT_SUMMARY[(strict - 1).coerceIn(0, 2)]
        featureBox.removeAllViews()
        STRICT_FEATURES.forEachIndexed { i, f ->
            val on = i < strict + 1
            val row = Ui.hbox(ctx).apply { setPadding(0, 0, 0, ctx.px(6)) }
            row.addView(Ui.text(ctx, if (on) "✓" else "–", TextType.BodyBold, if (on) R.color.accent_mint else R.color.text_muted), Ui.lp(ctx.px(22)))
            row.addView(Ui.text(ctx, if (i == 2 && driftOnly) "Blocks short videos & social feeds" else f, TextType.Small, if (on) R.color.text_primary else R.color.text_muted), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            featureBox.addView(row)
        }
        allowedHolder.visibility = if (strict != 1) View.VISIBLE else View.GONE
        soundLabel.text = LucentCore.TIMBRES[pad.timbre.coerceIn(0, 3)] + " pad" + if (pad.tuned) ", tuned" else ""
    }

    private fun save() {
        titleF.error(null)
        customDurF.error(null)
        tinyF.error(null)
        if (titleF.value.isEmpty()) {
            titleF.error("Enter a title for this block.")
            titleF.edit.requestFocus()
            return
        }
        val dur = duration()
        if (dur < 0) {
            customDurF.error("Set a duration from 5 to 480 min.")
            customDurF.edit.requestFocus()
            return
        }
        if (repKind != 0 && ruleError) {
            hintText.visibility = View.VISIBLE
            return
        }
        if (tinyF.value.isEmpty()) {
            tinyF.error("Write the first 5-minute step.")
            tinyF.edit.requestFocus()
            return
        }
        if (strict != 1) {
            allowed.validate()?.let {
                moreBox.visibility = View.VISIBLE
                it.requestFocus()
                return
            }
        }
        val r = rule()
        val needsFirstDay = r.interval > 1 || r.freq == 3 || r.end == 2
        val date = if (r.freq == 0 || task == null || task.startDate.isNotEmpty() || dateChanged || needsFirstDay) firstDay else ""
        val o = JSONObject()
            .put("id", task?.id ?: "")
            .put("title", titleF.value)
            .put("start_time", Ui.hhmm(startMin))
            .put("dur", dur)
            .put("repeat", r.toJson())
            .put("start_date", date)
            .put("bucket", bucket)
            .put("strict", strict)
            .put("tiny", tinyF.value)
            .put("launch", launchF.value)
            .put("allowed", allowed.rules().toJson())
            .put("pad", pad.toJson())
        val s = LucentCore.session()
        LucentCore.nSaveTask(o.toString())
        dlg.dismiss()
        host.changed()
        if (s.isLocked && s.taskId == task?.id) host.toast("Saved. The running Lockdown block keeps its settings until it ends.")
    }

    private fun show() {
        dlg.show()
        if (!editing) titleF.edit.requestFocus()
    }
}
