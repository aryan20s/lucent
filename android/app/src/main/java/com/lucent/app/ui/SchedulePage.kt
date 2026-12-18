package com.lucent.app.ui

import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R

/**
 * Schedule: a week strip, the chosen day's agenda, what the week holds by bucket, and habits.
 * The phone form of the desktop calendar with its side panel.
 */
class SchedulePage(host: MainActivity) : Page(host) {
    companion object {
        /** The day in view; kept across rebuilds and tab switches. */
        var selectedDay: String = ""
        private val MONTHS = listOf("Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec")
    }

    override fun build(): View {
        val ctx = host
        val today = Days.today()
        if (selectedDay.isEmpty()) selectedDay = today
        val (scroll, content) = Ui.page(ctx)
        content.addView(Ui.pageHeader(ctx, "Schedule", listOf(
            Ui.button(ctx, "New Habit…") { Dialogs.habit(host, null) },
            Ui.button(ctx, "New Block…", Btn.Primary) { BlockComposer.open(host, null, selectedDay) }
        )))

        val monday = Days.add(selectedDay, -((Days.weekday(selectedDay) + 6) % 7))
        val week = (0 until 7).map { Days.add(monday, it) }
        val agendas = week.associateWith { LucentCore.agenda(it) }
        content.addView(weekStrip(week, agendas, today))
        content.addView(dayCard(agendas[selectedDay] ?: LucentCore.agenda(selectedDay), today))
        content.addView(plannedCard(agendas.values.flatten().map { it.bucket to it.dur }))
        content.addView(habitsCard())
        return scroll
    }

    private fun weekStrip(week: List<String>, agendas: Map<String, List<com.lucent.app.AgendaItem>>, today: String): View {
        val ctx = host
        val card = Ui.card(ctx)
        val head = Ui.hbox(ctx)
        val (y0, m0, d0) = Days.ymd(week.first())
        val (y1, m1, d1) = Days.ymd(week.last())
        val range = if (m0 == m1) "${MONTHS[m0]} $d0 – $d1, $y1" else if (y0 == y1) "${MONTHS[m0]} $d0 – ${MONTHS[m1]} $d1, $y1"
        else "${MONTHS[m0]} $d0, $y0 – ${MONTHS[m1]} $d1, $y1"
        head.addView(Ui.button(ctx, "‹", Btn.Neutral, ButtonSize.Icon) { selectedDay = Days.add(selectedDay, -7); host.refresh() }
            .apply { contentDescription = "Previous week" })
        head.addView(Ui.text(ctx, range, TextType.BodyBold).apply { gravity = Gravity.CENTER }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(Ui.button(ctx, "›", Btn.Neutral, ButtonSize.Icon) { selectedDay = Days.add(selectedDay, 7); host.refresh() }
            .apply { contentDescription = "Next week" })
        if (today !in week) {
            head.addView(Ui.gapStart(Ui.button(ctx, "Today") { selectedDay = today; host.refresh() }, ctx, Dims.BTN_GAP))
        }
        card.addView(head, Ui.lp().apply { bottomMargin = ctx.px(10) })

        val days = Ui.hbox(ctx)
        week.forEachIndexed { i, d ->
            val sel = d == selectedDay
            val isToday = d == today
            val cell = Ui.vbox(ctx).apply {
                gravity = Gravity.CENTER_HORIZONTAL
                setPadding(0, ctx.px(6), 0, ctx.px(6))
                background = when {
                    sel -> Ui.gradient(ctx, 0xB854AEFF.toInt(), 0xC4226EE0.toInt(), 0x88B2E4FF.toInt(), 10f)
                    else -> Ui.ripple(ctx, Ui.wellBg(ctx))
                }
                setOnClickListener { selectedDay = d; host.refresh() }
                contentDescription = LucentCore.nDayLabel(d)
            }
            cell.addView(Ui.text(ctx, Days.WEEKDAY_SHORT[(i + 1) % 7].take(2), TextType.Small,
                if (sel) R.color.text_primary else R.color.text_muted).apply { gravity = Gravity.CENTER })
            cell.addView(Ui.text(ctx, Days.ymd(d).third.toString(), TextType.Title,
                if (isToday && !sel) R.color.accent_cyan else R.color.text_primary).apply { gravity = Gravity.CENTER })
            // One dot per bucket that has time that day
            val dots = Ui.hbox(ctx).apply { gravity = Gravity.CENTER; minimumHeight = ctx.px(8) }
            val buckets = agendas[d].orEmpty().map { it.bucket.coerceIn(0, 2) }.distinct().sorted()
            buckets.forEach { b ->
                dots.addView(View(ctx).apply { background = Ui.round(ctx, Ui.BUCKET_COLORS[b], 0, 3f) },
                    LinearLayout.LayoutParams(ctx.px(5), ctx.px(5)).apply { marginStart = ctx.px(1); marginEnd = ctx.px(1) })
            }
            cell.addView(dots, Ui.lp().apply { topMargin = ctx.px(3) })
            days.addView(cell, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { if (i > 0) marginStart = ctx.px(4) })
        }
        card.addView(days)
        return card
    }

    private fun dayCard(items: List<com.lucent.app.AgendaItem>, today: String): View {
        val ctx = host
        val card = Ui.card(ctx, LucentCore.nDayLabel(selectedDay))
        if (items.isEmpty()) {
            card.addView(Ui.placeholder(ctx, if (selectedDay == today) "No blocks today" else "No blocks on this day",
                "Create a time block to receive an on-time reminder.", "New Block…") {
                BlockComposer.open(host, null, selectedDay)
            })
            return card
        }
        val s = LucentCore.session()
        for (a in items.sortedBy { it.start }) {
            val active = s.active && s.taskId == a.taskId && a.day == today
            val bar = View(ctx).apply {
                background = Ui.round(ctx, Ui.BUCKET_COLORS[a.bucket.coerceIn(0, 2)], 0, 2f)
                layoutParams = LinearLayout.LayoutParams(ctx.px(4), ctx.px(34))
            }
            val sub = buildString {
                append(Ui.span(a.start, a.dur))
                if (a.moved) append("    Changed on this day only")
            }
            val trailing = mutableListOf<View>()
            when {
                active -> trailing.add(Ui.pill(ctx, "Active", ctx.col(R.color.accent_cyan)))
                a.done -> trailing.add(Ui.text(ctx, "✓", TextType.BodyBold, R.color.accent_mint).apply { setPadding(ctx.px(8), 0, ctx.px(8), 0) })
            }
            val row = Ui.row(ctx, a.title, sub, trailing, leading = bar,
                titleColor = if (a.done) R.color.text_muted else R.color.text_primary) { Dialogs.occurrence(host, a) }
            row.contentDescription = "${a.title}, ${Ui.span(a.start, a.dur)}"
            card.addView(row)
        }
        return card
    }

    private fun plannedCard(spans: List<Pair<Int, Int>>): View {
        val ctx = host
        val totals = IntArray(3)
        spans.forEach { (b, d) -> totals[b.coerceIn(0, 2)] += d }
        val sum = totals.sum()
        val card = Ui.card(ctx, "Planned This Week",
            trailing = if (sum > 0) Ui.text(ctx, Ui.durText(sum), TextType.BodyBold).apply { fontFeatureSettings = "tnum" } else null)
        if (sum <= 0) {
            card.addView(Ui.text(ctx, "Nothing planned in this range.", TextType.Small, R.color.text_muted))
            return card
        }
        listOf("Work", "Hobby", "Fun").forEachIndexed { b, name ->
            val row = Ui.hbox(ctx).apply { setPadding(0, ctx.px(4), 0, ctx.px(4)) }
            row.addView(Ui.text(ctx, name, TextType.Small, R.color.text_secondary), Ui.lp(ctx.px(54)))
            row.addView(MeterView(ctx, totals[b].toFloat() / sum, Ui.BUCKET_COLORS[b]), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            row.addView(Ui.text(ctx, Ui.durText(totals[b]), TextType.Small).apply {
                gravity = Gravity.END
                fontFeatureSettings = "tnum"
            }, Ui.lp(ctx.px(76)))
            card.addView(row)
        }
        return card
    }

    private fun habitsCard(): View {
        val ctx = host
        val habits = LucentCore.habits()
        val card = Ui.card(ctx, "Habits")
        if (habits.isEmpty()) {
            card.addView(Ui.placeholder(ctx, "No event-anchored habits",
                "Trigger brief reminders on phone unlock, idle return, or after a focus block.", "New Habit…") {
                Dialogs.habit(host, null)
            })
            return card
        }
        for (h in habits) {
            val sw = Ui.switch(ctx, h.enabled) { on -> LucentCore.nSetHabitEnabled(h.id, on); host.syncSystem() }
                .apply { contentDescription = "${h.title} enabled" }
            card.addView(Ui.row(ctx, h.title, LucentCore.triggerLabel(h.trigger), listOf(sw)) { Dialogs.habit(host, h) })
        }
        return card
    }
}
