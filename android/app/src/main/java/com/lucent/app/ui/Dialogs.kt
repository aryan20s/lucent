package com.lucent.app.ui

import android.text.Editable
import android.text.InputType
import android.text.TextWatcher
import android.view.Gravity
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.CheckBox
import android.widget.TextView
import com.lucent.app.AgendaItem
import com.lucent.app.CategoryRuleItem
import com.lucent.app.HabitItem
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.MatchRules
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PadTuning
import com.lucent.app.R
import com.lucent.app.Shelf
import com.lucent.app.ShelfItem
import com.lucent.app.alarm.IntentLauncher
import com.lucent.app.service.Ai
import com.lucent.app.service.LucentGuardService
import org.json.JSONObject

/** Every modal the desktop has, as Android dialogs with the same wording and validation. */
object Dialogs {
    private fun watch(vararg fields: LabeledField, onChange: () -> Unit) {
        val w = object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) = onChange()
        }
        fields.forEach { it.edit.addTextChangedListener(w) }
    }

    private fun label(host: MainActivity, s: String): TextView =
        Ui.text(host, s, TextType.Small, R.color.text_secondary).apply { setPadding(host.px(2), 0, 0, host.px(6)) }

    private fun gap(v: View, host: MainActivity, dp: Int = 12): View {
        v.layoutParams = ((v.layoutParams as? LinearLayout.LayoutParams) ?: Ui.lp()).apply { bottomMargin = host.px(dp) }
        return v
    }

    /** The reminder-sound row of a composer: what it is, ♪ Preview and Tune…. */
    private fun soundRow(host: MainActivity, pad: PadTuning): View {
        val row = Ui.hbox(host)
        val lbl = Ui.text(host, "", TextType.Small, R.color.text_secondary)
        val sync = { lbl.text = "Reminder sound: " + LucentCore.TIMBRES[pad.timbre.coerceIn(0, 3)] + if (pad.tuned) ", tuned" else "" }
        sync()
        row.addView(lbl, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(Ui.button(host, "♪ Preview") { PadAudioPlayer.play(pad) })
        row.addView(Ui.gapStart(Ui.button(host, "Tune…") { tune(host, pad, "Reminder Sound") { sync() } }, host, Dims.BTN_GAP))
        return gap(row, host)
    }

    // ---- Sound ----------------------------------------------------------------------------------

    /** Warm Pad Tuning for one sound: timbre, seed and shape, with live preview. */
    fun tune(host: MainActivity, pad: PadTuning, title: String, onChanged: () -> Unit) {
        val dlg = LucentDialog(host, title)
        val motif = MotifDotsView(host)
        val refresh = { motif.setMotif(LucentCore.computeMotif(pad)) }
        dlg.add(gap(Segmented(host, LucentCore.TIMBRES, pad.timbre.coerceIn(0, 3)) {
            pad.timbre = it
            refresh()
            onChanged()
            PadAudioPlayer.play(pad)
        }, host, 10))
        dlg.add(motif.apply { layoutParams = Ui.lp(ViewGroup.LayoutParams.MATCH_PARENT, host.px(40)) })
        val panel = LayoutInflater.from(host).inflate(R.layout.view_tune_panel, dlg.body, false)
        dlg.add(panel)
        TunePanelController(panel, pad) { refresh(); onChanged() }
        refresh()
        dlg.action("♪ Preview") {
            PadAudioPlayer.play(pad)
            motif.animatePlayback(pad.stepSec)
        }
        dlg.action("Done", Btn.Primary) { dlg.dismiss() }
        dlg.show()
    }

    // ---- Session --------------------------------------------------------------------------------

    /** Pause Block: how long, and the next step, kept until the block ends. */
    fun pause(host: MainActivity) {
        val s = LucentCore.session()
        if (s.pauseProblem.isNotEmpty()) {
            host.toast(s.pauseProblem)
            return
        }
        val dlg = LucentDialog(host, "Pause Block")
        val note = LabeledField(host, if (s.pauseLimited) "Next step, to pick this up again" else "Next step, to pick this up again (optional)", "Solve problem 4", s.tinyAction.takeIf { it != "Start for 5 minutes" } ?: "")
        dlg.add(note.view)
        var minutes = if (s.pauseLimited) 10 else 0
        val choices = if (s.pauseLimited) intArrayOf(5, 10, 15) else intArrayOf(0, 5, 15, 30, 60)
        val more = s.pausesLeft - 1
        dlg.add(label(host, "For"))
        dlg.add(gap(Segmented(host, choices.map { if (it == 0) "No Limit" else "$it min" }, choices.indexOf(minutes)) {
            minutes = choices[it]
        }, host, if (s.pauseLimited) 6 else 14))
        if (s.pauseLimited) dlg.add(gap(Ui.text(host, if (more <= 0) "The last pause of this block."
            else Ui.count(more, "more pause", "more pauses") + " after this one, once you have worked for as long as you paused.", TextType.Small, R.color.text_muted), host))
        dlg.action("Pause", Btn.Primary) {
            if (s.pauseLimited && note.value.isEmpty()) {
                note.error("Write where to pick this up again.")
                note.edit.requestFocus()
                return@action
            }
            LucentCore.nPauseFor(minutes, note.value)
            dlg.dismiss()
            host.changed()
        }
        dlg.cancel()
        dlg.show()
    }

    /** The phone's Quit: no reminders, prompts, limits or blocking for an hour or until tomorrow. */
    fun pauseLucent(host: MainActivity) {
        val d = JSONObject(LucentCore.nDaysOff())
        val dlg = LucentDialog(host, "Pause Lucent")
        dlg.add(gap(Ui.text(host, "Reminders, limits and blocking stop until Lucent is back.", TextType.Small, R.color.text_secondary), host, 14))
        fun choice(label: String, note: String, allowed: Boolean, tomorrow: Boolean) {
            dlg.add(Ui.button(host, label, Btn.Neutral, ButtonSize.Regular, allowed) {
                if (!LucentCore.nClose(tomorrow)) return@button
                dlg.dismiss()
                LucentCore.loadSettings()
                LucentGuardService.instance?.clearShield()
                host.changed()
            })
            dlg.add(gap(Ui.text(host, note, TextType.Small, R.color.text_muted).apply { setPadding(host.px(2), host.px(4), 0, 0) }, host, 14))
        }
        val hours = d.optInt("hours_left")
        choice("For 1 Hour", if (hours > 0) "Back at ${d.optString("hour_at")}. $hours of ${d.optInt("hours_max")} left today" else "Used twice today", hours > 0, false)
        val left = d.optInt("left")
        val off = d.optBoolean("off_today")
        val back = "Back at ${d.optString("tomorrow_at")}. "
        choice("Until Tomorrow", when {
            off -> back + "Today is a day off already"
            left > 0 -> back + "Takes 1 of " + Ui.count(left, "day off", "days off")
            else -> "No days off left. " + d.optString("next")
        }, off || left > 0, true)
        dlg.cancel()
        dlg.show()
    }

    fun adjust(host: MainActivity) {
        val dlg = LucentDialog(host, "Adjust Block")
        dlg.add(gap(Ui.text(host, "Time already spent still counts.", TextType.Small, R.color.text_secondary), host, 14))
        val choice = { label: String, style: Btn, f: () -> Unit ->
            dlg.add(gap(Ui.button(host, label, style, ButtonSize.Regular) { f(); dlg.dismiss(); host.changed() }, host, 8))
        }
        choice("Shrink to 10-Minute Step", Btn.Primary) { LucentCore.nShrink(600) }
        choice("Switch to 20-Minute Sprint", Btn.Neutral) { LucentCore.nShrink(1200) }
        val s = LucentCore.session()
        dlg.add(gap(Ui.button(host, "Pause Block…", Btn.Neutral, ButtonSize.Regular, s.running && s.pauseProblem.isEmpty()) { dlg.dismiss(); pause(host) }, host, 8))
        if (s.running && s.pauseProblem.isNotEmpty()) dlg.add(gap(Ui.text(host, s.pauseProblem, TextType.Small, R.color.text_muted), host, 8))
        dlg.cancel()
        dlg.show()
    }

    fun parkAndClose(host: MainActivity) {
        val dlg = LucentDialog(host, "Park & Close")
        val n = LucentCore.nParkCount()
        val off = JSONObject(LucentCore.nDaysOff())
        val costs = off.optBoolean("park_costs")
        val left = off.optInt("left")
        val msg = if (costs && left == 0) "No work yet today and no days off left. ${off.optString("next")}."
        else if (costs) "No work yet today, so this takes 1 of " + Ui.count(left, "day off.", "days off.")
        else if (n == 0) "Nothing to move. Repeating blocks still remind this evening."
        else Ui.count(n, "unfinished work block", "unfinished work blocks") + " will move to tomorrow."
        val allows = off.optString("park_allows")
        val opens = if (allows.isEmpty() || (costs && left == 0)) ""
            else "\n\n$allows ${if (" and " in allows) "are" else "is"} allowed until ${LucentCore.settings.resetTime}."
        dlg.add(TextView(host).apply {
            text = msg + opens
            textSize = 14f
            setTextColor(host.col(R.color.text_secondary))
            background = Ui.wellBg(host)
            setPadding(host.px(14), host.px(14), host.px(14), host.px(14))
        })
        dlg.action(if (costs) "Take Day Off" else "Enter Off-Duty Mode", Btn.Primary, !costs || left > 0) {
            if (costs) {
                if (!LucentCore.nDayOff()) return@action
                dlg.dismiss()
                host.changed()
                return@action
            }
            LucentCore.nPark()
            LucentCore.loadSettings()
            dlg.dismiss()
            host.changed()
            PadAudioPlayer.play(LucentCore.tuning)
            if (LucentCore.suggestion(true, TodayPage.suggestionIndex) != null) optionalActivity(host)
        }
        dlg.cancel()
        dlg.show()
    }

    private fun optionalActivity(host: MainActivity) {
        val dlg = LucentDialog(host, "Optional Activity")
        val box = Ui.vbox(host)
        dlg.add(box)
        fun fill() {
            box.removeAllViews()
            dlg.clearFooter()
            val pick = LucentCore.suggestion(true, TodayPage.suggestionIndex)
            if (pick == null) {
                dlg.action("Close") { dlg.dismiss() }
                return
            }
            val well = Ui.vbox(host).apply {
                background = Ui.round(host, 0x2E5CD4FF, 0x665CD4FF, Dims.RADIUS)
                setPadding(host.px(14), host.px(12), host.px(14), host.px(12))
            }
            val head = Ui.hbox(host)
            head.addView(Ui.text(host, pick.title, TextType.Title), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            if (pick.progress.isNotEmpty()) head.addView(Ui.pill(host, pick.progress, host.col(R.color.accent_cyan)))
            well.addView(head)
            val meta = "${pick.estMinutes} min" + if (pick.tinyAction.isNotEmpty()) "    ${pick.tinyAction}" else ""
            well.addView(Ui.text(host, meta, TextType.Small, R.color.text_muted).apply { setPadding(0, host.px(6), 0, 0) })
            box.addView(well)
            dlg.leadingAction("↻ Another", Btn.Neutral) { TodayPage.suggestionIndex++; fill() }
            dlg.action("Create Block…", Btn.Primary) {
                dlg.dismiss()
                BlockComposer.fromShelf(host, pick)
            }
            dlg.action("Close") { dlg.dismiss() }
        }
        fill()
        dlg.show()
    }

    /** Runs [then] now, or, when [held] by a strict block, once Emergency Exit has ended that block. */
    fun afterBlock(host: MainActivity, held: Boolean, then: () -> Unit) {
        if (held) emergencyExit(host, then) else then()
    }

    /** [then] runs after the block is ended here; closing the dialog drops it. */
    fun emergencyExit(host: MainActivity, then: (() -> Unit)? = null) {
        val dlg = LucentDialog(host, "Emergency Exit")
        val body = Ui.vbox(host)
        val session = LucentCore.session()
        var tab = if (then == null) 0 else 1
        val first = if (then != null && session.active) "End “${session.heldTitle.ifEmpty { session.title }}” first. " else ""
        val reason = LabeledField(host, first + "Reason (saved to Coach Digest)", "Brief note on why the session ended early")
        fun fill() {
            body.removeAllViews()
            dlg.clearFooter()
            if (tab == 0) {
                body.addView(Ui.text(host, "Temporary 30-minute utility access", TextType.H2, R.color.accent_cyan))
                body.addView(gap(Ui.text(host, "Allows calls, email, maps, transit, and banking while keeping entertainment locked.",
                    TextType.Small, R.color.text_secondary).apply { setPadding(0, host.px(4), 0, 0) }, host))
                val left = LucentCore.utilitySecondsLeft()
                if (left > 0) body.addView(Ui.inlineMessage(host, "Already active (${maxOf(1, (left + 59) / 60)} min remaining)"))
                dlg.action("Unlock for 30 min", Btn.Primary) {
                    LucentCore.nUtilityUnlock()
                    LucentGuardService.instance?.clearShield()
                    dlg.dismiss()
                    host.changed()
                }
                dlg.cancel()
            } else {
                body.addView(reason.view)
                LucentCore.exits().firstOrNull()?.let { last ->
                    val well = Ui.hbox(host).apply {
                        background = Ui.wellBg(host)
                        setPadding(host.px(12), host.px(10), host.px(12), host.px(10))
                    }
                    well.addView(Ui.text(host, last.time, TextType.Small, R.color.text_muted), Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginEnd = host.px(12) })
                    well.addView(Ui.text(host, last.reason, TextType.Small, R.color.text_secondary), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
                    body.addView(gap(well, host))
                }
                val end = dlg.action("End Active Block", Btn.Destructive, reason.value.length >= 4) {
                    val why = reason.value
                    if (why.length < 4) return@action
                    val res = JSONObject(LucentCore.nEmergencyExit(why))
                    dlg.dismiss()
                    LucentGuardService.instance?.clearShield()
                    host.changed()
                    then?.invoke()
                    if (res.optBoolean("repeat") && Ai.available(host)) {
                        Ai.post(host, "helium", res.optString("body")) { resp ->
                            if (resp == null) return@post
                            val reflection = LucentCore.nSaveExitReflection(res.optLong("id"), resp)
                            if (reflection.isNotEmpty()) host.toast(reflection)
                        }
                    }
                }
                watch(reason) { Ui.setEnabled(end, reason.value.length >= 4) }
                dlg.cancel()
            }
        }
        dlg.add(gap(Segmented(host, listOf("Utility Access", "Full Exit"), tab) {
            tab = it
            fill()
            if (it == 1) reason.edit.requestFocus()
        }, host, 14))
        dlg.add(body)
        fill()
        dlg.show()
    }

    /**
     * Tier 4 appeal for a blocked app or page. [ev] carries the shield event: app, label, domain,
     * url, title, context, cache_target, task_id.
     */
    fun appeal(host: MainActivity, ev: JSONObject) {
        val dlg = LucentDialog(host, "Appeal")
        val isWeb = ev.optString("url").isNotEmpty() || ev.optString("domain").isNotEmpty()
        val label = ev.optString("label").ifEmpty { ev.optString("domain").ifEmpty { ev.optString("app") } }
        val block = LucentCore.session().active
        val what = if (isWeb) "Only this page" else label
        var always = false
        fun scope() = if (!always) what + (if (block) ", until this block ends." else ", until ${LucentCore.settings.resetTime}.")
            else what + (if (block) ", whenever this task runs." else ", every day.") + " It may be allowed only once."
        val info = Ui.vbox(host).apply {
            background = Ui.wellBg(host)
            setPadding(host.px(12), host.px(10), host.px(12), host.px(10))
            addView(Ui.text(host, label, TextType.BodyBold))
        }
        dlg.add(gap(info, host))
        val reason = LabeledField(host, if (block) "Why is this needed for the current block?" else "Why is this needed?", "e.g. Watching MIT 8.01 lecture for Problem 2")
        dlg.add(reason.view)
        val note = Ui.text(host, scope(), TextType.Small, R.color.text_muted)
        var pending = false
        var done = false
        dlg.add(label(host, "Ask for"))
        dlg.add(gap(Segmented(host, listOf("Allow Once", "Allow Always"), 0) {
            always = it == 1
            note.text = scope()
        }, host, 6))
        dlg.add(gap(note, host))
        val feedback = Ui.inlineMessage(host, "").apply { visibility = View.GONE }
        dlg.add(feedback)
        fun say(msg: String, ok: Boolean) {
            feedback.text = msg
            feedback.background = Ui.round(host, if (ok) 0x245CD4FF else 0x24FF9CB0, if (ok) 0x665CD4FF else 0x66FF9CB0)
            feedback.visibility = View.VISIBLE
        }
        lateinit var submit: TextView
        submit = dlg.action("Submit Appeal", Btn.Primary) {
            if (pending) return@action
            if (done) {
                dlg.dismiss()
                return@action
            }
            val why = reason.value
            if (why.length < 4) {
                say("Add a short reason this is needed for the block.", false)
                return@action
            }
            if (!Ai.available(host)) {
                say("AI review is off. Add a Gemini API key in Settings to turn it on.", false)
                return@action
            }
            pending = true
            submit.text = "Checking…"
            Ui.setEnabled(submit, false)
            say("Checking the appeal…", true)
            val req = JSONObject(ev.toString()).put("reason", why).put("always", always)
            Ai.post(host, "helium", LucentCore.nAppealRequest(req.toString())) { resp ->
                pending = false
                submit.text = "Submit Appeal"
                Ui.setEnabled(submit, true)
                val r = JSONObject(LucentCore.nApplyAppeal(req.toString(), resp ?: ""))
                when {
                    !r.optBoolean("network") ->
                        say("AI review is unreachable. Check the network connection and the key in Settings.", false)
                    !r.optBoolean("approved") -> say(r.optString("reason").ifEmpty { "Appeal declined." }, false)
                    else -> {
                        val until = if (r.optBoolean("in_block")) "until this block ends" else "until " + LucentCore.settings.resetTime
                        LucentGuardService.instance?.clearShield()
                        if (r.optBoolean("less")) { // approved, but for less than was asked: said before it closes
                            say("Allowed once, $until. " + r.optString("reason"), true)
                            submit.text = "Done"
                            done = true
                        } else {
                            dlg.dismiss()
                            host.toast(when {
                                r.optBoolean("whitelisted") -> "Always allowed: ${if (r.optBoolean("page")) "this page" else label} was added to the block’s allowed apps and sites"
                                r.optBoolean("always") -> "Always allowed"
                                else -> "Allowed $until"
                            })
                        }
                        host.changed()
                    }
                }
            }
        }
        dlg.cancel()
        dlg.show()
    }

    // ---- Habits, shelves -------------------------------------------------------------------

    private val HABIT_TRIGGERS = intArrayOf(1, 2, 3)

    fun habit(host: MainActivity, h: HabitItem?) {
        val dlg = LucentDialog(host, if (h != null) "Edit Habit" else "New Habit")
        val title = LabeledField(host, "Habit title", "Drink water and stretch", h?.title ?: "")
        dlg.add(title.view)
        var trigger = h?.trigger?.takeIf { it in HABIT_TRIGGERS } ?: 1
        dlg.add(label(host, "Trigger event"))
        dlg.add(gap(Segmented(host, listOf("System Unlock", "Idle 15 min", "After Block"), HABIT_TRIGGERS.indexOf(trigger)) {
            trigger = HABIT_TRIGGERS[it]
        }, host))
        val tiny = LabeledField(host, "First 5-minute step", "Fill the bottle", h?.tiny?.takeIf { it != "Start for 5 minutes" } ?: "")
        dlg.add(tiny.view)
        val launch = LabeledField(host, "Link or app to open (optional)", "https://ocw.mit.edu or an app package", h?.launch ?: "",
            InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI)
        dlg.add(launch.view)
        val pad = h?.pad?.copy() ?: LucentCore.tuning.copy(seed = LucentCore.randomSeed())
        dlg.add(soundRow(host, pad))
        if (h != null) {
            dlg.leadingAction("Delete") {
                dlg.dismiss()
                LucentCore.nDeleteHabit(h.id)
                host.deleted("${h.title} deleted")
            }
        }
        dlg.action(if (h != null) "Save Changes" else "Save Habit", Btn.Primary) {
            if (title.value.isEmpty()) {
                title.error("Enter a title for this habit.")
                title.edit.requestFocus()
                return@action
            }
            if (tiny.value.isEmpty()) {
                tiny.error("Write the first 5-minute step.")
                tiny.edit.requestFocus()
                return@action
            }
            LucentCore.nSaveHabit(JSONObject().put("id", h?.id ?: "").put("title", title.value).put("trigger", trigger)
                .put("tiny", tiny.value).put("launch", launch.value).put("bucket", h?.bucket ?: 0).put("pad", pad.toJson()).toString())
            dlg.dismiss()
            host.changed()
        }
        dlg.cancel()
        dlg.show()
        if (h == null) title.edit.requestFocus()
    }

    /** Add Shelf / Edit Shelf: one of the user's own lists. [shown] receives the list to show. */
    fun shelfList(host: MainActivity, shelf: Shelf?, shown: (Int) -> Unit) {
        val dlg = LucentDialog(host, if (shelf != null) "Edit Shelf" else "Add Shelf")
        val name = LabeledField(host, "Shelf name", "To-Read", shelf?.name ?: "")
        dlg.add(name.view)
        var bucket = shelf?.bucket ?: 2
        dlg.add(label(host, "Time on its items counts as"))
        dlg.add(gap(Segmented(host, listOf("Work", "Hobby", "Fun"), bucket) { bucket = it }, host))
        if (shelf != null) {
            val n = LucentCore.shelves().count { it.shelf == shelf.id }
            if (n > 0) dlg.add(gap(Ui.text(host, "Deleting this shelf also deletes its " + if (n == 1) "item." else "$n items.", TextType.Small, R.color.text_muted), host))
            dlg.leadingAction("Delete") {
                dlg.dismiss()
                LucentCore.nDeleteShelfList(shelf.id)
                host.deleted(shelf.name + (if (n > 0) " and " + Ui.count(n, "item", "items") else "") + " deleted")
            }
        }
        dlg.action(if (shelf != null) "Save Changes" else "Add Shelf", Btn.Primary) {
            val r = JSONObject(LucentCore.nSaveShelfList(JSONObject().put("id", shelf?.id ?: -1).put("name", name.value).put("bucket", bucket).toString()))
            val problem = r.optString("problem")
            if (problem.isNotEmpty()) {
                name.error(problem)
                name.edit.requestFocus()
                return@action
            }
            shown(r.optInt("id"))
            dlg.dismiss()
            host.changed()
        }
        dlg.cancel()
        dlg.show()
        if (shelf == null) name.edit.requestFocus()
    }

    fun shelfItem(host: MainActivity, item: ShelfItem?, shelfForNew: Int) {
        val dlg = LucentDialog(host, if (item != null) "Edit Shelf Item" else "Add Shelf Item")
        val lists = LucentCore.shelfLists()
        var shelf = item?.shelf ?: shelfForNew
        var shelfChanged = {}
        val progress = LabeledField(host, "Progress", "Ep 1", item?.progress ?: if (shelf == LucentCore.WATCH_SHELF) "Ep 1" else "")
        dlg.add(label(host, "Shelf"))
        dlg.add(gap(Ui.scrolling(Segmented(host, lists.map { it.name }, lists.indexOfFirst { it.id == shelf }) { shelf = lists[it].id; shelfChanged() }), host))
        val title = LabeledField(host, "Title", "Title of show, game, hobby, or task", item?.title ?: "")
        val row = Ui.hbox(host).apply { gravity = android.view.Gravity.TOP }
        row.addView(title.view, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { bottomMargin = host.px(12) })
        row.addView(progress.view, Ui.lp(host.px(104)).apply { marginStart = host.px(8); bottomMargin = host.px(12) })
        dlg.add(row)
        val duration = DurationPicker(host, item?.estMinutes ?: 25)
        dlg.add(duration.view)
        val steps = StepsEditor(host, item?.steps ?: emptyList(), required = lists.any { it.id == shelf && it.bucket == 0 })
        dlg.add(steps.view)
        // A due date, for things on a Work shelf
        var due = item?.due.orEmpty()
        val today = Days.today()
        val presets = listOf("", today, Days.add(today, 1))
        val dueBox = Ui.vbox(host)
        dueBox.addView(label(host, "Due"))
        lateinit var dueSeg: Segmented
        val picked = Ui.text(host, item?.dueLabel.orEmpty(), TextType.Small, R.color.accent_amber)
        fun showPicked() { picked.visibility = if (due in presets) View.GONE else View.VISIBLE }
        dueSeg = Segmented(host, listOf("None", "Today", "Tomorrow", "Pick…"), presets.indexOf(due).let { if (it < 0) 3 else it }) {
            if (it < 3) { due = presets[it]; showPicked() }
            else {
                val (y, m, d) = Days.ymd(due.ifEmpty { today })
                android.app.DatePickerDialog(host, { _, yy, mm, dd ->
                    due = Days.of(yy, mm, dd)
                    picked.text = LucentCore.nDayLabel(due)
                    if (due in presets) dueSeg.select(presets.indexOf(due), false)
                    showPicked()
                }, y, m, d).apply { setOnCancelListener { dueSeg.select(presets.indexOf(due).let { i -> if (i < 0) 3 else i }, false) } }.show()
            }
        }
        dueBox.addView(gap(dueSeg, host, 6))
        dueBox.addView(gap(picked, host, 8))
        showPicked()
        fun workShelf() = lists.any { it.id == shelf && it.bucket == 0 }
        shelfChanged = {
            dueBox.visibility = if (workShelf()) View.VISIBLE else View.GONE
            steps.setRequired(workShelf())
        }
        shelfChanged()
        dlg.add(dueBox)
        val launch = LabeledField(host, "Link or app to open (optional)", "Web link or app package", item?.launchTarget ?: "",
            InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI)
        dlg.add(launch.view)
        if (item != null) {
            dlg.leadingAction("Delete") {
                dlg.dismiss()
                LucentCore.nDeleteShelf(item.id)
                host.deleted("Item removed from shelf")
            }
        }
        dlg.action(if (item != null) "Save Changes" else "Add Item", Btn.Primary) {
            if (title.value.isEmpty()) {
                title.error("Enter a title for this item.")
                title.edit.requestFocus()
                return@action
            }
            if (!duration.check()) return@action
            if (steps.steps().isEmpty() && workShelf()) {
                steps.error("Write the first 5-minute step.")
                return@action
            }
            LucentCore.nSaveShelf(JSONObject().put("id", item?.id ?: "").put("shelf", shelf).put("title", title.value)
                .put("progress", progress.value).put("est", duration.minutes).put("steps", steps.steps().joinToString("\n")).put("launch", launch.value).put("due", due).toString())
            dlg.dismiss()
            host.changed()
        }
        dlg.cancel()
        dlg.show()
        if (item == null) title.edit.requestFocus()
    }

    // ---- Statistics --------------------------------------------------------------------------------

    private val RULE_BUCKETS = listOf("Work", "Hobby", "Fun", "Mindless Drift")
    private val DEFAULT_CATEGORY_NAMES = setOf("", "Work", "Hobby", "Fun", "Mindless Drift", "Communication", "System", "Uncategorized")

    private val LIMIT_MINUTES = intArrayOf(-1, 0, 15, 30, 60) // -1: no limit
    private val CHECKIN_MINUTES = intArrayOf(0, 5, 10, 15, 30)

    /** Add Rule / Edit Rule. A [rule] without an id is a new one, filled in from a tapped app or site. */
    fun categoryRule(host: MainActivity, rule: CategoryRuleItem?) {
        val editing = !rule?.id.isNullOrEmpty()
        val dlg = LucentDialog(host, if (editing) "Edit Rule" else "Add Rule")
        val ruleName = LabeledField(host, "Rule name", "Lecture sites", rule?.name ?: "")
        dlg.add(ruleName.view)
        val editor = RulesEditor(host, rule?.rules ?: MatchRules(), RulesEditor.Mode.Rule)
        dlg.add(editor.view)
        dlg.onBack = editor::closeSuggestions
        var bucket = rule?.bucket?.coerceIn(0, 3) ?: 0
        val name = LabeledField(host, "Category label (shown in charts & breakdowns)", "Work, Study, 3D Art, Gaming, or Mindless Drift",
            rule?.category ?: "Work")
        dlg.add(label(host, "Life bucket"))
        dlg.add(gap(Segmented(host, RULE_BUCKETS, bucket) {
            // Keep a custom label; replace one that is still a built-in default. Drift is known by its label
            if (it == 3 || name.value in DEFAULT_CATEGORY_NAMES) name.edit.setText(RULE_BUCKETS[it])
            bucket = it
        }, host))
        dlg.add(name.view)

        var limited = rule?.hasLimit == true
        val mins = LabeledField(host, null, "45", ((rule?.limitSec?.takeIf { it >= 0 } ?: 900) / 60).toString(), InputType.TYPE_CLASS_NUMBER)
        mins.edit.contentDescription = "Minutes a day"
        mins.edit.filters = arrayOf(android.text.InputFilter.LengthFilter(3))
        var checkin = (rule?.checkinSec ?: 0) / 60
        var offDuty = rule?.allowOffDuty == true
        val timed = Ui.vbox(host) // the minutes and check-ins of a limit that is not a plain block
        val lifted = Ui.vbox(host) // any limit, a plain block too
        fun preset() = if (limited) LIMIT_MINUTES.indexOf(mins.value.toIntOrNull() ?: -2) else 0
        fun showTimed() {
            timed.visibility = if (limited && (mins.value != "0" || mins.edit.hasFocus())) View.VISIBLE else View.GONE
            lifted.visibility = if (limited) View.VISIBLE else View.GONE
        }
        dlg.add(label(host, "Daily limit"))
        val presets = Segmented(host, listOf("None", "Block", "15 min", "30 min", "60 min"), preset()) {
            limited = it > 0
            mins.edit.clearFocus()
            if (it > 0) mins.edit.setText(LIMIT_MINUTES[it].toString())
            mins.error(null)
            showTimed()
            // The minutes and check-ins open below: bring them into view
            if (limited) lifted.post { lifted.requestRectangleOnScreen(android.graphics.Rect(0, 0, lifted.width, lifted.height)) }
        }
        dlg.add(gap(presets, host))
        val minsRow = Ui.hbox(host)
        minsRow.addView(mins.view, Ui.lp(host.px(80)).apply { bottomMargin = 0 })
        val reset = String.format(java.util.Locale.US, "%02d:00", LucentCore.settings.resetHour)
        minsRow.addView(Ui.text(host, "minutes a day for everything this rule matches. Resets at $reset.", TextType.Small, R.color.text_muted),
            Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = host.px(10) })
        timed.addView(gap(minsRow, host))
        timed.addView(label(host, "Check in every"))
        timed.addView(gap(Segmented(host, listOf("Off", "5 min", "10 min", "15 min", "30 min"), CHECKIN_MINUTES.indexOf(checkin)) {
            checkin = CHECKIN_MINUTES[it]
        }, host))
        dlg.add(timed)
        lifted.addView(CheckBox(host).apply {
            text = "Allow after Park & Close"
            textSize = 14f
            setTextColor(host.col(R.color.text_primary))
            buttonTintList = android.content.res.ColorStateList(arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
                intArrayOf(host.col(R.color.accent_cyan), host.col(R.color.text_muted)))
            minHeight = host.px(48)
            isChecked = offDuty
            setOnCheckedChangeListener { _, on -> offDuty = on }
        })
        lifted.addView(gap(Ui.text(host, "Unblocked from then until $reset, or until you go back to work.", TextType.Small, R.color.text_muted), host))
        dlg.add(lifted)
        watch(mins) { if (limited && preset() != presets.selected) presets.select(preset(), false) }
        showTimed()

        if (editing) {
            dlg.leadingAction("Delete") {
                dlg.dismiss()
                LucentCore.nDeleteCategoryRule(rule.id)
                host.deleted("${rule.name} deleted")
            }
        }
        dlg.action(if (editing) "Save Changes" else "Save Rule", Btn.Primary) {
            ruleName.error(null)
            name.error(null)
            if (ruleName.value.isEmpty()) {
                ruleName.error("Enter a name for this rule.")
                ruleName.edit.requestFocus()
                return@action
            }
            editor.validate()?.let {
                it.requestFocus()
                return@action
            }
            if (name.value.isEmpty()) {
                name.error("Enter a category name.")
                name.edit.requestFocus()
                return@action
            }
            val limit = if (limited) mins.value.toIntOrNull() ?: -2 else -1
            if (limited && limit !in 0..600) {
                mins.error("0 to 600")
                mins.edit.requestFocus()
                return@action
            }
            val n = LucentCore.nSaveCategoryRule(JSONObject().put("id", rule?.id ?: "").put("rules", editor.rules().toJson())
                .put("name", ruleName.value).put("bucket", bucket).put("category", name.value)
                .put("limit_min", limit).put("checkin_min", checkin).put("allow_off_duty", offDuty).toString())
            dlg.dismiss()
            host.refresh()
            if (n > 0) host.toast("Recategorized " + Ui.count(n, "activity event", "activity events"))
        }
        dlg.cancel()
        dlg.show()
    }

    private val GOAL_WINDOWS = intArrayOf(14, 20, 30)
    private val GOAL_TARGETS = intArrayOf(0, 60, 75, 85)
    private val GOAL_BASELINES = intArrayOf(5, 15, 30, 45)

    fun goals(host: MainActivity) {
        val s = LucentCore.settings
        var window = s.goalWindow
        var target = s.goalTarget
        var baseline = s.goalBaseline
        val dlg = LucentDialog(host, "Progress Goals")
        val goalText = Ui.text(host, "", TextType.Small, R.color.text_muted)
        val baseText = Ui.text(host, "", TextType.Small, R.color.text_muted)
        fun sync() {
            goalText.text = if (target <= 0) "Counts active days across the rolling window without a percentage target."
            else {
                val req = ((window * target + 50) / 100).coerceIn(1, window)
                val rest = maxOf(0, window - req)
                "$req of $window days meets the goal, leaving $rest " + if (rest == 1) "open rest day." else "open rest days."
            }
            baseText.text = "A day qualifies with any completed block, habit, or at least $baseline min of Work or Hobby."
        }
        dlg.add(label(host, "Rolling window"))
        dlg.add(gap(Segmented(host, listOf("14 days", "20 days", "30 days"), GOAL_WINDOWS.indexOf(window)) { window = GOAL_WINDOWS[it]; sync() }, host))
        dlg.add(label(host, "Consistency goal"))
        dlg.add(gap(Segmented(host, listOf("Off", "60%", "75%", "85%"), GOAL_TARGETS.indexOf(target)) { target = GOAL_TARGETS[it]; sync() }, host, 6))
        dlg.add(gap(goalText, host))
        dlg.add(label(host, "Daily active baseline"))
        dlg.add(gap(Segmented(host, listOf("5 min", "15 min", "30 min", "45 min"), GOAL_BASELINES.indexOf(baseline)) { baseline = GOAL_BASELINES[it]; sync() }, host, 6))
        dlg.add(baseText)
        sync()
        dlg.action("Save Goals", Btn.Primary) {
            LucentCore.saveSettings(JSONObject().put("goal_window", window).put("goal_target", target).put("goal_baseline", baseline))
            dlg.dismiss()
            host.refresh()
        }
        dlg.cancel()
        dlg.show()
    }

    // ---- Settings ----------------------------------------------------------------------------------

    fun deleteAll(host: MainActivity) {
        val dlg = LucentDialog(host, "Delete All Local Data")
        dlg.add(Ui.inlineMessage(host, "Permanently delete all blocks, habits, shelf items, limits, and statistics?", R.color.accent_pink))
        dlg.add(Ui.text(host, "This action cannot be undone.", TextType.Small, R.color.text_secondary))
        dlg.action("Delete All Data", Btn.Destructive) {
            LucentCore.nClearAllData()
            LucentCore.loadSettings()
            dlg.dismiss()
            host.changed()
            host.toast("All local data deleted")
        }
        dlg.cancel()
        dlg.show()
    }

    fun geminiKey(host: MainActivity) {
        val dlg = LucentDialog(host, "Gemini API Key")
        val has = Ai.key(host).isNotBlank()
        val key = LabeledField(host, "API key", if (has) "Saved — enter a new key to replace it" else "Paste your key", "",
            InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD)
        dlg.add(key.view)
        dlg.add(Ui.text(host, "Used for AI checks of unknown apps and sites during Focused and Lockdown blocks, appeals, and exit reflections. Stored only on this device.",
            TextType.Small, R.color.text_muted))
        if (has) {
            dlg.leadingAction("Remove") {
                Ai.setKey(host, "")
                dlg.dismiss()
                host.refresh()
                host.toast("AI review turned off")
            }
        }
        dlg.action("Save Key", Btn.Primary) {
            if (key.value.isEmpty()) {
                key.error("Paste a Gemini API key.")
                key.edit.requestFocus()
                return@action
            }
            Ai.setKey(host, key.value)
            dlg.dismiss()
            host.refresh()
        }
        dlg.cancel()
        dlg.show()
        key.edit.requestFocus()
    }

    // ---- Schedule ----------------------------------------------------------------------------------

    /** A done block is to do again on that day; without one, today. */
    fun markNotDone(host: MainActivity, id: String, title: String, day: String = "", start: Int = 0) {
        if (!LucentCore.nMarkNotDone(id, day, start)) return
        host.changed()
        host.toast("$title marked as not done") { if (LucentCore.nUndo()) host.changed() }
    }

    /** The desktop calendar's details card for one occurrence: what, when, and what to do with it. */
    fun occurrence(host: MainActivity, a: AgendaItem) {
        val t = LucentCore.task(a.taskId) ?: return
        val today = Days.today()
        val s = LucentCore.session()
        val active = s.isFor(t.id) && a.day == today
        val dlg = LucentDialog(host, t.title)
        if (active) dlg.add(gap(Ui.pill(host, "Active", host.col(R.color.accent_cyan)).apply {
            layoutParams = Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT)
        }, host))
        dlg.add(Ui.keyValue(host, "When", LucentCore.nDayLabel(a.day) + ", " + Ui.span(a.start, a.dur)))
        if (a.done) {
            val status = Ui.keyValue(host, "Status", "Done").apply { gravity = Gravity.CENTER_VERTICAL }
            status.getChildAt(1).layoutParams = Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT) // the arrow right after it
            if (!active) status.addView(Ui.undo(host, "Mark as Not Done") {
                dlg.dismiss()
                markNotDone(host, t.id, t.title, a.day, a.start)
            })
            dlg.add(status)
        }
        if (a.moved) {
            val usual = Ui.parseHhmm(t.startTime).coerceAtLeast(0)
            val (k, v) = if (a.seriesDay == a.day) "Usually" to Ui.span(usual, t.dur)
            else "Moved from" to (LucentCore.nDayLabel(a.seriesDay).substringAfter(", ") + ", " + Ui.hhmm(usual))
            dlg.add(Ui.keyValue(host, k, v))
            dlg.add(gap(Ui.buttonRow(host, listOf(Ui.button(host, "Restore") {
                val msg = LucentCore.nMoveTaskDay(t.id, a.seriesDay, a.seriesDay, usual, t.dur)
                dlg.dismiss()
                host.changed()
                host.toast(msg) { if (LucentCore.nUndo()) host.changed() }
            })).apply { setPadding(host.px(96), 0, 0, 0) }, host, 8))
        }
        dlg.add(Ui.keyValue(host, "Repeats", t.repeatLabel))
        dlg.add(Ui.keyValue(host, "Life bucket", LucentCore.bucketLabel(t.bucket)))
        dlg.add(Ui.keyValue(host, "Strictness", LucentCore.strictLabel(t.strict)))
        if (t.steps.isNotEmpty()) dlg.add(Ui.keyValue(host, if (t.steps.size > 1) "Steps" else "First step", t.steps.joinToString("\n")))
        if (t.description.isNotEmpty()) dlg.add(Ui.keyValue(host, "Description", t.description))
        if (t.launch.isNotEmpty()) dlg.add(Ui.keyValue(host, "Opens", t.launch))
        if (t.allowedSummary.isNotEmpty() && t.strict != 1) dlg.add(Ui.keyValue(host, "Allowed apps", t.allowedSummary))
        val sound = Ui.hbox(host)
        sound.addView(Ui.keyValue(host, "Sound", LucentCore.TIMBRES[t.pad.timbre.coerceIn(0, 3)] + " pad" + if (t.pad.tuned) ", tuned" else "")
            .apply { layoutParams = Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f) })
        sound.addView(Ui.button(host, "♪", Btn.Neutral, ButtonSize.Icon) { PadAudioPlayer.play(t.pad) }.apply { contentDescription = "Play sound" })
        dlg.add(sound)

        val actions = mutableListOf<View>()
        if (!a.done && !active && a.day == today) {
            actions.add(Ui.button(host, "Start") {
                dlg.dismiss()
                afterBlock(host, LucentCore.session().isStrict) {
                    LucentCore.startTask(t.id, false)
                    if (t.launch.isNotEmpty()) IntentLauncher.launch(host, t.launch)
                    host.selectTab(MainActivity.TAB_TODAY)
                    host.changed()
                }
            })
            actions.add(Ui.button(host, "5 min") {
                dlg.dismiss()
                afterBlock(host, LucentCore.session().isStrict) {
                    LucentCore.startTask(t.id, true)
                    host.selectTab(MainActivity.TAB_TODAY)
                    host.changed()
                }
            })
        }
        actions.add(Ui.button(host, "Change This Day…") {
            dlg.dismiss()
            changeDay(host, t.title, a, t.repeating)
        })
        dlg.add(Ui.gapTop(Ui.buttonRow(host, actions), host, 12))

        dlg.leadingAction("Delete") {
            dlg.dismiss()
            if (!t.repeating) {
                LucentCore.nDeleteTask(t.id)
                host.deleted("${t.title} deleted")
            } else {
                scope(host, t.title, "Delete it only on ${LucentCore.nDayLabel(a.seriesDay).substringAfter(", ")}, or delete the whole repeating block?",
                    destructive = true, one = {
                        LucentCore.nSkipTaskDay(t.id, a.seriesDay)
                        host.deleted("${t.title} removed from ${LucentCore.nDayLabel(a.seriesDay).substringAfter(", ")}")
                    }, all = {
                        LucentCore.nDeleteTask(t.id)
                        host.deleted("${t.title} deleted")
                    })
            }
        }
        dlg.action("Edit…") { dlg.dismiss(); BlockComposer.open(host, t) }
        dlg.action("Close") { dlg.dismiss() }
        dlg.show()
    }

    /** "Only this day, or every day?" — asked before a change to a repeating block. */
    fun scope(host: MainActivity, title: String, question: String, destructive: Boolean, one: () -> Unit, all: () -> Unit) {
        val dlg = LucentDialog(host, title)
        dlg.add(Ui.text(host, question, TextType.Body, R.color.text_secondary))
        dlg.action("Only This Day", if (destructive) Btn.Neutral else Btn.Primary) { dlg.dismiss(); one() }
        dlg.action(if (destructive) "Whole Block" else "All Days", if (destructive) Btn.Destructive else Btn.Neutral) { dlg.dismiss(); all() }
        dlg.cancel()
        dlg.show()
    }

    /** Moves or resizes one day of a block: the phone's form of dragging it on the desktop calendar. */
    private fun changeDay(host: MainActivity, title: String, a: AgendaItem, repeating: Boolean) {
        val dlg = LucentDialog(host, if (repeating) "Change This Day" else "Move Block")
        var day = a.day
        var start = a.start
        val dateBtn = Ui.button(host, LucentCore.nDayLabel(day), Btn.Neutral, ButtonSize.Regular) {}
        val timeBtn = Ui.button(host, Ui.hhmm(start), Btn.Neutral, ButtonSize.Regular) {}
        dateBtn.setOnClickListener {
            val (y, m, d) = Days.ymd(day)
            android.app.DatePickerDialog(host, { _, yy, mm, dd -> day = Days.of(yy, mm, dd); dateBtn.text = LucentCore.nDayLabel(day) }, y, m, d).show()
        }
        timeBtn.setOnClickListener {
            android.app.TimePickerDialog(host, { _, hh, mi -> start = hh * 60 + mi; timeBtn.text = Ui.hhmm(start) }, start / 60, start % 60, true).show()
        }
        val dur = LabeledField(host, "Duration (min)", "25", a.dur.toString(), InputType.TYPE_CLASS_NUMBER)
        dlg.add(label(host, "Date"))
        dlg.add(gap(dateBtn.apply { layoutParams = Ui.lp() }, host))
        dlg.add(label(host, "Start"))
        dlg.add(gap(timeBtn.apply { layoutParams = Ui.lp() }, host))
        dlg.add(dur.view)
        if (repeating) dlg.add(Ui.text(host, "Other days of $title stay as they are.", TextType.Small, R.color.text_muted))
        dlg.action("Save", Btn.Primary) {
            val m = dur.value.toIntOrNull()
            if (m == null || m !in 5..480) {
                dur.error("Set a duration from 5 to 480 min.")
                dur.edit.requestFocus()
                return@action
            }
            val msg = LucentCore.nMoveTaskDay(a.taskId, a.seriesDay, day, start, m)
            dlg.dismiss()
            host.changed()
            if (msg.isNotEmpty()) host.toast(msg) { if (LucentCore.nUndo()) host.changed() }
        }
        dlg.cancel()
        dlg.show()
    }
}
