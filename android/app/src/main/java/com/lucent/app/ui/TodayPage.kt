package com.lucent.app.ui

import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.SessionState
import com.lucent.app.ShelfItem
import com.lucent.app.alarm.IntentLauncher
import com.lucent.app.alarm.Reminders
import org.json.JSONObject
import java.util.Locale

/** One tab. Pages are rebuilt from the database after every change; [tick] runs each second. */
abstract class Page(val host: MainActivity) {
    abstract fun build(): View
    open fun tick(s: SessionState) {}
}

class TodayPage(host: MainActivity) : Page(host) {
    private var timerView: TextView? = null
    private var meter: MeterView? = null
    private var shownRunning: Boolean? = null
    private var shownActive: Boolean? = null

    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        val s = LucentCore.session()
        shownRunning = s.running
        shownActive = s.active
        content.addView(hero(s))
        content.addView(todaysBlocks(s))
        suggestionCard()?.let { content.addView(it) }
        return scroll
    }

    override fun tick(s: SessionState) {
        // A state change (paused elsewhere, block ended) redraws; otherwise only the clock moves
        if (s.active != shownActive || (s.active && s.running != shownRunning)) {
            host.refresh()
            return
        }
        if (!s.active) return
        timerView?.text = mmss(s.remainingSec)
        meter?.set(fraction(s), host.col(R.color.accent_cyan))
    }

    private fun fraction(s: SessionState): Float =
        if (s.totalSec > 0) 1f - s.remainingSec.toFloat() / s.totalSec.toFloat() else 0f

    private fun hero(s: SessionState): View {
        val ctx = host
        val card = Ui.card(ctx)
        val set = LucentCore.settings
        if (s.active) {
            val top = Ui.hbox(ctx).apply { gravity = Gravity.TOP }
            val left = Ui.vbox(ctx)
            var meta = LucentCore.bucketLabel(s.bucket)
            if (s.tinyMode) meta += " (5 min)" else if (!s.running) meta += " (Paused)"
            left.addView(Ui.line(ctx, "${LucentCore.strictLabel(s.strict)}    $meta", TextType.Small, R.color.text_muted))
            left.addView(Ui.text(ctx, s.title, TextType.H1).apply { setPadding(0, ctx.px(6), 0, 0) })
            val sub = when {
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

            // Lockdown is neither paused nor shortened; Emergency Exit is its one way out
            if (!s.isLocked) card.addView(Ui.buttonRow(ctx, listOf(
                Ui.button(ctx, if (s.running) "Pause" else "Resume") { LucentCore.nTogglePause(); host.changed() },
                Ui.button(ctx, "Adjust…") { Dialogs.adjust(host) }
            )))
            val actions = mutableListOf<View>()
            if (s.isLocked) actions.add(Ui.button(ctx, "Emergency Exit…", Btn.Neutral, ButtonSize.Regular) { Dialogs.emergencyExit(host) })
            else actions.add(Ui.button(ctx, "Complete Block", if (s.launchTarget.isEmpty()) Btn.Primary else Btn.Neutral, ButtonSize.Regular) {
                completeBlock(host)
            })
            if (s.launchTarget.isNotEmpty()) {
                actions.add(Ui.button(ctx, "Open Target", Btn.Primary, ButtonSize.Regular) {
                    if (!IntentLauncher.launch(ctx, s.launchTarget)) host.toast("Could not open target. Check the address or app.")
                })
            }
            card.addView(Ui.gapTop(Ui.buttonRow(ctx, actions, end = true), ctx, 10))
        } else if (set.offDuty) {
            card.addView(Ui.text(ctx, "Off-Duty Mode", TextType.H1))
            card.addView(Ui.text(ctx, "Only blocks and habits already scheduled remind until morning.", TextType.Small, R.color.text_secondary).apply { setPadding(0, ctx.px(4), 0, 0) })
            card.addView(MeterView(ctx, 1f, ctx.col(R.color.accent_mint)), Ui.lp().apply { topMargin = ctx.px(14); bottomMargin = ctx.px(14) })
            card.addView(Ui.buttonRow(ctx, listOf(Ui.button(ctx, "Resume Focus", Btn.Neutral, ButtonSize.Regular) {
                LucentCore.saveSettings(JSONObject().put("off_duty", false))
                host.changed()
            }), end = true))
        } else {
            val tasks = LucentCore.tasks()
            card.addView(Ui.text(ctx, if (tasks.isEmpty()) "Ready to Focus" else "Free Time", TextType.H1))
            val next = LucentCore.nNextLabel()
            card.addView(Ui.text(ctx, next.ifEmpty { "Schedule a block to begin." }, TextType.Small, R.color.text_secondary)
                .apply { setPadding(0, ctx.px(4), 0, 0) })
            card.addView(MeterView(ctx, 0f, ctx.col(R.color.accent_cyan)), Ui.lp().apply { topMargin = ctx.px(14); bottomMargin = ctx.px(14) })
            card.addView(Ui.buttonRow(ctx, listOf(
                Ui.button(ctx, "New Block…", Btn.Primary, ButtonSize.Regular) { BlockComposer.open(host, null) }
            ), end = true))
        }
        return card
    }

    private fun todaysBlocks(s: SessionState): View {
        val ctx = host
        val todays = LucentCore.tasks().filter { it.active || it.today != null }
            .sortedBy { it.today?.start ?: -1 }
        val card = Ui.card(ctx, "Today’s Blocks",
            actions = if (todays.isEmpty()) emptyList() else listOf(Ui.button(ctx, "New Block…") { BlockComposer.open(host, null) }))
        if (todays.isEmpty()) {
            card.addView(Ui.placeholder(ctx, "No blocks scheduled for today", "Create a time block to receive an on-time reminder.", "New Block…") {
                BlockComposer.open(host, null)
            })
            return card
        }
        for (t in todays) {
            val active = s.active && s.taskId == t.id
            val done = t.doneToday && !active
            val start = t.today?.start ?: Ui.parseHhmm(t.startTime)
            val dur = t.today?.dur ?: t.dur
            val trailing = mutableListOf<View>()
            when {
                active -> trailing.add(Ui.pill(ctx, "Active", ctx.col(R.color.accent_cyan)))
                done -> trailing.add(Ui.text(ctx, "✓", TextType.BodyBold, R.color.accent_mint).apply { setPadding(ctx.px(8), 0, ctx.px(8), 0) })
                else -> {
                    trailing.add(Ui.button(ctx, "5 min") { startTask(t.id, true, t.launch) })
                    trailing.add(Ui.button(ctx, "Start") { startTask(t.id, false, t.launch) })
                }
            }
            val title = t.title
            val row = Ui.row(ctx, title, Ui.span(start, dur), trailing,
                titleColor = if (done) R.color.text_muted else R.color.text_primary) { BlockComposer.open(host, t) }
            if (active) row.background = Ui.ripple(ctx, Ui.round(ctx, 0x2E5CD4FF, 0x665CD4FF, Dims.RADIUS))
            row.contentDescription = "$title, ${Ui.span(start, dur)}. Edit"
            card.addView(row)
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
            Ui.button(ctx, "Open") { startShelf(host, item, false) },
            Ui.button(ctx, "5 min") { startShelf(host, item, true) },
            Ui.button(ctx, "↻", size = ButtonSize.Icon) { suggestionIndex++; host.refresh() }.apply { contentDescription = "Another suggestion" }
        )), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(Ui.button(ctx, "Hide") { suggestionHidden = true; host.refresh() })
        card.addView(Ui.gapTop(row, ctx, 12))
        return card
    }

    companion object {
        var suggestionIndex = 0
        var suggestionHidden = false

        fun mmss(secs: Int): String {
            val v = secs.coerceAtLeast(0)
            return if (v >= 3600) String.format(Locale.US, "%d:%02d:%02d", v / 3600, (v % 3600) / 60, v % 60)
            else String.format(Locale.US, "%02d:%02d", v / 60, v % 60)
        }

        /** Completes the block and shows any After Block habit it triggers. */
        fun completeBlock(host: MainActivity) {
            val after = LucentCore.nComplete()
            host.changed()
            Reminders.dispatch(host, com.lucent.app.ReminderData.list(after))
        }

        /** Starts a shelf item as a session that counts as its shelf's life bucket. */
        fun startShelf(host: MainActivity, item: ShelfItem, tiny: Boolean) {
            Dialogs.afterBlock(host, LucentCore.session().isStrict) {
                LucentCore.startAdHoc(item.title, item.tinyAction, item.launchTarget, item.bucket,
                    if (tiny) 5 else item.estMinutes, tiny, source = "shelf")
                if (item.launchTarget.isNotEmpty()) IntentLauncher.launch(host, item.launchTarget)
                host.selectTab(MainActivity.TAB_TODAY)
                host.changed()
            }
        }
    }
}
