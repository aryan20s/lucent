package com.lucent.app.ui

import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.NextUp
import com.lucent.app.PlanItem
import com.lucent.app.R
import com.lucent.app.SessionState
import com.lucent.app.ShelfItem
import com.lucent.app.alarm.IntentLauncher
import com.lucent.app.alarm.Reminders
import com.lucent.app.service.LucentGuardService
import org.json.JSONObject
import java.util.Locale

/** One tab. Pages are rebuilt from the database after every change; [tick] runs each second. */
abstract class Page(val host: MainActivity) {
    abstract fun build(): View
    open fun tick(s: SessionState) {}
}

class TodayPage(host: MainActivity) : Page(host) {
    private var timerView: TextView? = null
    private var pauseView: TextView? = null
    private var meter: MeterView? = null
    private var shownRunning: Boolean? = null
    private var shownActive: Boolean? = null
    private var shownCancel = false
    private var shownTitle = ""

    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        val s = LucentCore.session()
        shownRunning = s.running
        shownActive = s.active
        shownCancel = s.canCancel
        shownTitle = s.title
        val (waiting, next) = LucentCore.todo()
        guardNotice()?.let { content.addView(it) }
        content.addView(hero(s, next))
        content.addView(todaysBlocks(s))
        content.addView(todoCard(waiting))
        if (!s.active) suggestionCard()?.let { content.addView(it) } // nothing else is offered during a block
        return scroll
    }

    override fun tick(s: SessionState) {
        // A state change (paused elsewhere, block ended) redraws; otherwise only the clock moves
        if (s.active != shownActive || (s.active && (s.running != shownRunning || s.canCancel != shownCancel || s.title != shownTitle))) {
            host.refresh()
            return
        }
        if (!s.active) return
        timerView?.text = mmss(s.remainingSec)
        meter?.set(fraction(s), host.col(R.color.accent_cyan))
        pauseView?.takeIf { s.running && it.text.toString() != s.pauseLabel }?.let {
            it.text = s.pauseLabel
            Ui.setEnabled(it, s.pauseProblem.isEmpty())
        }
    }

    private fun fraction(s: SessionState): Float =
        if (s.totalSec > 0) 1f - s.remainingSec.toFloat() / s.totalSec.toFloat() else 0f

    /** Without the app guard nothing is blocked and nobody asks what is next: said once, at the top. */
    private fun guardNotice(): View? {
        val ctx = host
        if (LucentCore.qaMode || LucentGuardService.isEnabled(ctx)) return null
        val card = Ui.card(ctx, "App guard is off")
        card.addView(Ui.text(ctx, "Scheduled reminders work. Blocking, Plan Today at first use and time checks need it.", TextType.Small, R.color.text_secondary))
        card.addView(Ui.gapTop(Ui.buttonRow(ctx, listOf(Ui.button(ctx, "Set Up…") { host.selectTab(MainActivity.TAB_SETTINGS) }), end = true), ctx, 10))
        return card
    }

    private fun hero(s: SessionState, next: NextUp?): View {
        val ctx = host
        val card = Ui.card(ctx)
        val set = LucentCore.settings
        if (set.closed) {
            val at = java.text.SimpleDateFormat("HH:mm", Locale.US).format(java.util.Date(set.closedUntil * 1000))
            card.addView(Ui.text(ctx, "Lucent Is Paused", TextType.H1))
            card.addView(Ui.text(ctx, "No reminders, limits or blocking until $at.", TextType.Small, R.color.text_secondary).apply { setPadding(0, ctx.px(4), 0, ctx.px(12)) })
            card.addView(Ui.buttonRow(ctx, listOf(Ui.button(ctx, "Resume Lucent", Btn.Primary, ButtonSize.Regular) {
                LucentCore.nReopen()
                host.changed()
            }), end = true))
        } else if (s.active) {
            val top = Ui.hbox(ctx).apply { gravity = Gravity.TOP }
            val left = Ui.vbox(ctx)
            var meta = LucentCore.bucketLabel(s.bucket)
            if (s.tinyMode) meta += " (5 min)" else if (s.softEnded) meta += " (Time\u2019s up)" else if (!s.running) meta += " (Paused)"
            if (s.heldTitle.isNotEmpty()) meta += " \u00B7 then \u201C${s.heldTitle}\u201D"
            left.addView(Ui.line(ctx, "${LucentCore.strictLabel(s.strict)}    $meta", TextType.Small, R.color.text_muted))
            left.addView(Ui.text(ctx, s.title, TextType.H1).apply { setPadding(0, ctx.px(6), 0, 0) })
            val sub = when {
                s.allTicked -> "All steps are done"
                s.tinyAction.isNotEmpty() -> "Next step: ${s.tinyAction}"
                s.launchTarget.isNotEmpty() -> s.launchTarget
                else -> "Focus session in progress"
            }
            left.addView(Ui.text(ctx, sub, TextType.Small, R.color.text_secondary).apply { setPadding(0, ctx.px(4), 0, 0) })
            top.addView(left, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            val timer = Ui.text(ctx, mmss(s.remainingSec), TextType.Display).apply {
                fontFeatureSettings = "tnum"
                setPadding(ctx.px(12), 0, 0, 0)
            }
            timerView = timer
            top.addView(timer, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
            card.addView(top)

            val m = MeterView(ctx, fraction(s), ctx.col(R.color.accent_cyan))
            meter = m
            card.addView(m, Ui.lp().apply { topMargin = ctx.px(14); bottomMargin = ctx.px(14) })

            if (s.checklist.isNotEmpty() && s.source != "habit") {
                card.addView(ChecklistView(ctx) { host.refresh() }.show(s).view, Ui.lp().apply { bottomMargin = ctx.px(12) })
            }

            // Lockdown is neither paused nor shortened; Emergency Exit is its one way out
            if (!s.ownLocked) card.addView(Ui.buttonRow(ctx, listOf(
                Ui.button(ctx, if (s.running) s.pauseLabel else "Resume") {
                    if (LucentCore.session().running) Dialogs.pause(host) else { LucentCore.nResume(); host.changed() }
                }.also {
                    pauseView = it
                    Ui.setEnabled(it, !s.running || s.pauseProblem.isEmpty())
                },
                Ui.button(ctx, "Adjust…") { Dialogs.adjust(host) }
            )))
            val actions = mutableListOf<View>()
            if (s.canCancel) actions.add(Ui.button(ctx, "Cancel", Btn.Neutral, ButtonSize.Regular) {
                val kept = LucentCore.nCancel()
                host.changed()
                if (kept > 0) host.toast("Block cancelled. Its $kept min still count.")
                else if (kept == 0) host.toast("Block cancelled")
            })
            if (s.ownLocked) actions.add(Ui.button(ctx, "Emergency Exit…", Btn.Neutral, ButtonSize.Regular) { Dialogs.emergencyExit(host) })
            else actions.add(Ui.button(ctx, "Complete Block", if (s.launchTarget.isEmpty() || s.allTicked) Btn.Primary else Btn.Neutral, ButtonSize.Regular) {
                completeBlock(host)
            })
            if (s.launchTarget.isNotEmpty()) {
                actions.add(Ui.button(ctx, "Open Target", if (s.allTicked) Btn.Neutral else Btn.Primary, ButtonSize.Regular) {
                    if (!IntentLauncher.launch(ctx, s.launchTarget)) host.toast("Could not open target. Check the address or app.")
                })
            }
            card.addView(Ui.gapTop(Ui.buttonRow(ctx, actions, end = true), ctx, 10))
        } else if (set.offDuty) {
            val dayOff = JSONObject(LucentCore.nDaysOff()).optBoolean("off_today")
            card.addView(Ui.text(ctx, if (dayOff) "Day Off" else "Off-Duty Mode", TextType.H1))
            card.addView(Ui.text(ctx, if (dayOff) "Only scheduled blocks, habits and due dates remind today." else "Only blocks and habits already scheduled remind until morning.", TextType.Small, R.color.text_secondary).apply { setPadding(0, ctx.px(4), 0, 0) })
            card.addView(MeterView(ctx, 1f, ctx.col(R.color.accent_mint)), Ui.lp().apply { topMargin = ctx.px(14); bottomMargin = ctx.px(14) })
            card.addView(Ui.buttonRow(ctx, listOf(Ui.button(ctx, "Resume Focus", Btn.Neutral, ButtonSize.Regular) {
                LucentCore.nResumeFocus() // a day off is given back
                host.changed()
            }), end = true))
        } else {
            card.addView(Ui.text(ctx, next?.item?.title ?: "Ready to Focus", TextType.H1))
            card.addView(Ui.text(ctx, if (next != null) "Up next, ${next.whenText}" else "Nothing is waiting. Plan something small.", TextType.Small, R.color.text_secondary)
                .apply { setPadding(0, ctx.px(4), 0, 0) })
            card.addView(MeterView(ctx, 0f, ctx.col(R.color.accent_cyan)), Ui.lp().apply { topMargin = ctx.px(14); bottomMargin = ctx.px(14) })
            next?.item?.takeIf { it.steps.size > 1 }?.let { card.addView(StepLines.view(ctx, it.steps), Ui.lp().apply { bottomMargin = ctx.px(12) }) }
            card.addView(Ui.buttonRow(ctx, listOfNotNull(
                Ui.button(ctx, "Plan Today…", if (next == null) Btn.Primary else Btn.Neutral, ButtonSize.Regular) { host.openPlan() },
                next?.let { n -> Ui.button(ctx, "Start", Btn.Primary, ButtonSize.Regular) { startItem(n.item, n.timed, false) } }
            ), end = true))
        }
        return card
    }

    private fun startItem(item: PlanItem, timed: Boolean, tiny: Boolean) {
        Dialogs.afterBlock(host, LucentCore.session().isStrict) {
            val r = JSONObject(LucentCore.nAct(JSONObject().put("act", "start").put("id", item.id).put("task", timed).put("timed", timed).put("tiny", tiny).toString()))
            if (r.optString("open") == "plan") host.openPlan(r.optString("pick"))
            else if (!r.optBoolean("ok")) host.toast("Could not start this. Try again.")
            else if (r.optString("launch").isNotEmpty()) IntentLauncher.launch(host, r.optString("launch"))
            host.changed()
        }
    }

    /** "4 ▾": opens the steps below its row. */
    private fun stepsButton(id: String, n: Int): View = Ui.button(host, "$n " + if (stepsOpen == id) "▴" else "▾") {
        stepsOpen = if (stepsOpen == id) "" else id
        host.refresh()
    }.apply { contentDescription = Ui.count(n, "step", "steps") }

    private fun openSteps(steps: List<String>, item: PlanItem?): View {
        val ctx = host
        val box = StepLines.view(ctx, steps).apply { setPadding(ctx.px(12), 0, ctx.px(12), ctx.px(10)) }
        if (item != null) box.addView(Ui.gapTop(Ui.buttonRow(ctx, listOf(
            Ui.button(ctx, "Edit…") { editItem(item) }, Ui.button(ctx, "5 min") { startItem(item, false, true) })), ctx, 8))
        return box
    }

    private fun editItem(item: PlanItem) {
        if (item.isTask) LucentCore.task(item.id)?.let { BlockComposer.open(host, it) }
        else LucentCore.shelves().find { it.id == item.id }?.let { Dialogs.shelfItem(host, it, it.shelf) }
    }

    private fun todoCard(items: List<PlanItem>): View {
        val ctx = host
        val card = Ui.card(ctx, "To Do")
        card.addView(CaptureView(ctx) { host.changed() }.view)
        for (it in items.take(TODO_ROWS)) {
            val sub = it.note + if (it.step.isEmpty()) "" else "    " + it.step
            card.addView(Ui.row(ctx, it.title, sub, listOf(
                if (it.steps.isEmpty()) Ui.button(ctx, "Steps…") { editItem(it) } else stepsButton(it.id, it.steps.size),
                Ui.button(ctx, "Start") { startItem(it, false, false) },
                Ui.button(ctx, "×", Btn.Flat, ButtonSize.Icon) {
                    if (it.isTask) LucentCore.nDeleteTask(it.id) else LucentCore.nDeleteShelf(it.id)
                    host.deleted("${it.title} deleted")
                }.apply { contentDescription = "Delete ${it.title}" }
            )))
            if (stepsOpen == it.id) card.addView(openSteps(it.steps, it))
        }
        if (items.size > TODO_ROWS) card.addView(Ui.text(ctx, "${items.size - TODO_ROWS} more in Plan Today", TextType.Small, R.color.text_muted))
        return card
    }

    private fun todaysBlocks(s: SessionState): View {
        val ctx = host
        val todays = LucentCore.tasks().filter { it.active || it.today != null }
            .sortedBy { it.today?.epoch ?: 0L } // 00:30 is still tonight, so it comes last
        val card = Ui.card(ctx, "Today’s Blocks",
            actions = if (todays.isEmpty()) emptyList() else listOf(Ui.button(ctx, "New Block…") { BlockComposer.open(host, null) }))
        if (todays.isEmpty()) {
            card.addView(Ui.placeholder(ctx, "No blocks scheduled for today", "Create a time block to receive an on-time reminder.", "New Block…") {
                BlockComposer.open(host, null)
            })
            return card
        }
        for (t in todays) {
            val active = s.isFor(t.id)
            val done = t.doneToday && !active
            val start = t.today?.start ?: Ui.parseHhmm(t.startTime)
            val dur = t.today?.dur ?: t.dur
            val trailing = mutableListOf<View>()
            when {
                active -> trailing.add(Ui.pill(ctx, "Active", ctx.col(R.color.accent_cyan)))
                done -> {
                    trailing.add(Ui.text(ctx, "Done", TextType.Small, R.color.text_muted))
                    trailing.add(Ui.undo(ctx, "Mark ${t.title} as Not Done") { Dialogs.markNotDone(host, t.id, t.title) })
                }
                else -> {
                    trailing.add(Ui.button(ctx, "5 min") { startTask(t.id, true, t.launch) })
                    trailing.add(Ui.button(ctx, "Start") { startTask(t.id, false, t.launch) })
                }
            }
            val title = t.title
            val listed = !active && t.steps.size > 1 // a running block's steps are above, with their ticks
            val row = Ui.row(ctx, title, Ui.span(start, dur), if (listed) listOf(stepsButton(t.id, t.steps.size)) + trailing else trailing,
                titleColor = if (done) R.color.text_muted else R.color.text_primary) { BlockComposer.open(host, t) }
            if (active) row.background = Ui.ripple(ctx, Ui.round(ctx, 0x2E5CD4FF, 0x665CD4FF, Dims.RADIUS))
            row.contentDescription = "$title, ${Ui.span(start, dur)}. Edit"
            card.addView(row)
            if (listed && stepsOpen == t.id) card.addView(openSteps(t.steps, null))
        }
        return card
    }

    private fun startTask(id: String, tiny: Boolean, launch: String) {
        Dialogs.afterBlock(host, LucentCore.session().isStrict) {
            LucentCore.startTask(id, tiny)
            if (launch.isNotEmpty()) IntentLauncher.launch(host, launch)
            host.changed()
        }
    }

    private fun suggestionCard(): View? {
        val ctx = host
        val offDuty = LucentCore.settings.offDuty
        val item = LucentCore.suggestion(offDuty, suggestionIndex) ?: return null
        if (suggestionHidden) {
            val card = Ui.card(ctx, "Free Time")
            card.addView(Ui.buttonRow(ctx, listOf(Ui.button(ctx, "Show Suggestion") { suggestionHidden = false; host.refresh() })))
            return card
        }
        val card = Ui.card(ctx, if (offDuty) "Optional Activity" else "Free-Time Suggestion",
            trailing = Ui.text(ctx, "${item.estMinutes} min", TextType.Small, R.color.text_muted))
        val titleRow = Ui.hbox(ctx)
        titleRow.addView(Ui.text(ctx, item.title, TextType.Title), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        if (item.progress.isNotEmpty()) titleRow.addView(Ui.pill(ctx, item.progress, ctx.col(R.color.accent_cyan)))
        card.addView(titleRow)
        if (item.tinyAction.isNotEmpty()) {
            card.addView(Ui.text(ctx, item.tinyAction, TextType.Small, R.color.text_muted).apply { setPadding(0, ctx.px(4), 0, 0) })
        }
        val row = Ui.hbox(ctx)
        row.addView(Ui.buttonRow(ctx, listOf(
            Ui.button(ctx, "Create Block…") { BlockComposer.fromShelf(host, item) },
            Ui.button(ctx, "↻", size = ButtonSize.Icon) { suggestionIndex++; host.refresh() }.apply { contentDescription = "Another suggestion" }
        )), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(Ui.button(ctx, "Hide") { suggestionHidden = true; host.refresh() })
        card.addView(Ui.gapTop(row, ctx, 12))
        return card
    }

    companion object {
        private const val TODO_ROWS = 4
        private var stepsOpen = "" // the task whose steps are open
        var suggestionIndex = if (LucentCore.qaMode) 0 else (0..9999).random()
        var suggestionHidden = false

        fun mmss(secs: Int): String {
            val v = secs.coerceAtLeast(0)
            return if (v >= 3600) String.format(Locale.US, "%d:%02d:%02d", v / 3600, (v % 3600) / 60, v % 60)
            else String.format(Locale.US, "%02d:%02d", v / 60, v % 60)
        }

        /** Completes the block and shows any After Block habit it triggers. */
        fun completeBlock(host: MainActivity) {
            val s = LucentCore.session()
            val after = LucentCore.nComplete()
            host.changed()
            if (s.active && s.source != "habit") host.toast("${s.title} completed") { if (LucentCore.nUndo()) host.changed() }
            Reminders.dispatch(host, com.lucent.app.ReminderData.list(after))
        }

        /** Starts a shelf item for 5 minutes, as a session that counts as its shelf's life bucket. */
        fun startShelf(host: MainActivity, item: ShelfItem) {
            Dialogs.afterBlock(host, LucentCore.session().isStrict) {
                LucentCore.startAdHoc(item.title, item.tinyAction, item.launchTarget, item.bucket,
                    5, true, source = "shelf", steps = item.steps)
                if (item.launchTarget.isNotEmpty()) IntentLauncher.launch(host, item.launchTarget)
                host.selectTab(MainActivity.TAB_TODAY)
                host.changed()
            }
        }
    }
}
