package com.lucent.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.LinearLayout
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import org.json.JSONArray
import org.json.JSONObject

/** Statistics: Progress (consistency, momentum, balance), Activity (where the time went) and Categories (the rules that sort it). */
class StatsPage(host: MainActivity) : Page(host) {
    companion object {
        var mode = 0
        var range = 1
        var filter = ""
        private val RANGE_DAYS = intArrayOf(1, 7, 30, 0)
        private const val DRIFT = "Mindless Drift"
        private const val AWAY_COLOR = 0x8C7890AE.toInt()

        /** The colour of a category wherever it shows: a custom one takes its life bucket's. */
        fun categoryColor(ctx: Context, cat: String, bucket: Int): Int = when {
            cat == DRIFT -> Ui.BUCKET_COLORS[3]
            cat == "Communication" -> ctx.col(R.color.accent_amber)
            cat == "System" || bucket !in 0..2 -> 0xB89ABAE0.toInt() // in no life bucket
            else -> Ui.BUCKET_COLORS[bucket]
        }
    }

    private val days get() = RANGE_DAYS[range]

    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        val actions = mutableListOf<View>()
        if (mode == 0) {
            actions.add(Ui.button(ctx, "Goals…") { Dialogs.goals(host) })
            actions.add(Ui.button(ctx, "Copy Digest", Btn.Primary) { copyDigest() })
        } else if (mode == 1) {
            actions.add(Ui.button(ctx, "Copy Digest", Btn.Primary) { copyDigest() })
        } else {
            actions.add(Ui.button(ctx, "Add Rule…", Btn.Primary) { Dialogs.categoryRule(host, null) })
        }
        content.addView(Ui.pageHeader(ctx, "Statistics", actions))
        content.addView(Segmented(ctx, listOf("Progress", "Activity", "Categories"), mode) { mode = it; host.refresh() }
            .apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(8) } })
        if (mode == 2) {
            CategoriesTab(host, content)
            return scroll
        }
        content.addView(Segmented(ctx, listOf("Today", "7 Days", "30 Days", "All"), range) { range = it; host.refresh() }
            .apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) } })
        if (mode == 0) progress(content) else activity(content)
        return scroll
    }

    // ---- Shared pieces ------------------------------------------------------------------------

    private class Kpi(val label: String, val value: String, val valueColor: Int, val sub: String = "", val subColor: Int = R.color.text_muted,
                      val meter: Float = -1f, val target: Float = -1f, val meterColor: Int = R.color.accent_cyan)

    /** Four headline numbers, two per row. */
    private fun kpiGrid(content: LinearLayout, kpis: List<Kpi>) {
        val ctx = host
        kpis.chunked(2).forEach { pair ->
            val row = Ui.hbox(ctx).apply { gravity = Gravity.TOP }
            pair.forEachIndexed { i, k ->
                val card = Ui.vbox(ctx).apply {
                    background = Ui.cardBg(ctx)
                    setPadding(ctx.px(14), ctx.px(12), ctx.px(14), ctx.px(12))
                    minimumHeight = ctx.px(92)
                }
                card.addView(Ui.line(ctx, k.label, TextType.Small, R.color.text_muted))
                card.addView(Ui.line(ctx, k.value, TextType.Title, k.valueColor).apply {
                    fontFeatureSettings = "tnum"
                    setPadding(0, ctx.px(6), 0, 0)
                })
                if (k.sub.isNotEmpty()) card.addView(Ui.line(ctx, k.sub, TextType.Small, k.subColor).apply { setPadding(0, ctx.px(2), 0, 0) })
                if (k.meter >= 0f) {
                    card.addView(MeterView(ctx, k.meter, ctx.col(k.meterColor), k.target), Ui.lp().apply { topMargin = ctx.px(8) })
                }
                row.addView(card, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { if (i > 0) marginStart = ctx.px(Dims.CARD_GAP) })
            }
            content.addView(row, Ui.lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) })
        }
    }

    private fun legend(items: List<Pair<String, Int>>, columns: Int): View {
        val ctx = host
        val box = Ui.vbox(ctx)
        items.chunked(columns).forEach { rowItems ->
            val row = Ui.hbox(ctx).apply { setPadding(0, ctx.px(6), 0, 0) }
            rowItems.forEach { (label, color) ->
                val cell = Ui.hbox(ctx)
                cell.addView(View(ctx).apply { background = Ui.round(ctx, color, 0, 3f) }, LinearLayout.LayoutParams(ctx.px(10), ctx.px(10)))
                cell.addView(Ui.line(ctx, label, TextType.Small, R.color.text_secondary), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = ctx.px(6) })
                row.addView(cell, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            }
            repeat(columns - rowItems.size) { row.addView(View(ctx), Ui.lp(0, 1, 1f)) }
            box.addView(row)
        }
        return box
    }

    // ---- Progress -----------------------------------------------------------------------------

    private fun progress(content: LinearLayout) {
        val ctx = host
        val ps = JSONObject(LucentCore.nProgress(days))
        val window = ps.optInt("window")
        val qualified = ps.optInt("qualified")
        val target = ps.optInt("target_pct")
        val goalMet = ps.optBoolean("goal_met")
        val pct = ps.optInt("consistency_pct")
        val tinyWins = ps.optInt("breakthroughs")
        val partial = ps.optInt("partial")
        val intentional = ps.optInt("intentional", -1)
        val intentionalText = if (intentional >= 0) "$intentional%" else "—"

        kpiGrid(content, listOf(
            Kpi("Consistency", "$qualified of $window days", if (goalMet) R.color.accent_mint else R.color.text_primary,
                when { target <= 0 -> "$pct%"; goalMet -> "Goal met"; else -> "Target $target%" },
                if (goalMet) R.color.accent_mint else R.color.text_muted,
                pct / 100f, if (target > 0) target / 100f else -1f, if (goalMet) R.color.accent_mint else R.color.accent_cyan),
            Kpi("Focus time", Ui.hm(ps.optLong("focus")), R.color.accent_cyan,
                if (partial > 0 && tinyWins > 0) "+$partial partial" else ""),
            Kpi("Completed blocks", ps.optInt("blocks").toString(), R.color.accent_mint,
                when { tinyWins > 0 -> "$tinyWins from 5 min"; partial > 0 -> "+$partial partial"; else -> "" },
                if (tinyWins > 0) R.color.accent_mint else R.color.text_muted),
            Kpi("Intentional time", intentionalText, if (intentional >= 80) R.color.accent_mint else R.color.text_primary,
                meter = if (intentional >= 0) intentional / 100f else -1f, meterColor = R.color.accent_mint)
        ))

        // Chosen Momentum: tap a tile or a bar to read that day
        val rolling = points(ps.optJSONArray("rolling"))
        val daily = points(ps.optJSONArray("daily"))
        val light = ps.optInt("light")
        val summary = "Last $window days: $qualified active" + if (light > 0) "    $light light" else ""
        val readout = Ui.line(ctx, summary, TextType.Small, R.color.text_muted)
        val card = Ui.card(ctx, "Chosen Momentum", trailing = readout)
        val strip = ConsistencyStrip(ctx, rolling)
        val chart = MomentumChart(ctx, daily)
        strip.onSelect = { i ->
            if (i < 0) { readout.text = summary; readout.setTextColor(ctx.col(R.color.text_muted)) }
            else {
                val p = rolling[i]
                val chosen = maxOf(p.focus, p.work + p.hobby + p.play)
                readout.text = listOfNotNull(p.label, if (p.qualified) "Active" else if (p.light) "Light day" else "Rest day",
                    if (chosen > 0) Ui.hm(chosen) else null, if (p.blocks > 0) Ui.count(p.blocks, "block", "blocks") else null).joinToString("    ")
                readout.setTextColor(ctx.col(R.color.accent_cyan))
            }
        }
        chart.onSelect = { i ->
            if (i < 0) { readout.text = summary; readout.setTextColor(ctx.col(R.color.text_muted)) }
            else {
                val p = daily[i]
                val total = maxOf(p.focus, p.work + p.hobby + p.play)
                readout.text = listOfNotNull(p.label, Ui.hm(total),
                    if (p.hobby >= 60) "Hobby ${Ui.hm(p.hobby)}" else null, if (p.play >= 60) "Fun ${Ui.hm(p.play)}" else null,
                    if (p.blocks > 0) Ui.count(p.blocks, "block", "blocks") else null).joinToString("    ")
                readout.setTextColor(ctx.col(R.color.accent_cyan))
            }
        }
        card.addView(strip)
        card.addView(chart, Ui.lp().apply { topMargin = ctx.px(10) })
        content.addView(card)

        // Chosen Life Balance
        val work = ps.optLong("work"); val hobby = ps.optLong("hobby"); val play = ps.optLong("fun"); val drift = ps.optLong("drift")
        val prior = ps.optLong("prior_drift", -1)
        val total = work + hobby + play + drift
        val trailing = when {
            prior >= 0 && drift + 60 <= prior -> Ui.text(ctx, "Drift down ${Ui.hm(prior - drift)}", TextType.SmallBold, R.color.accent_mint)
            total > 0 -> Ui.text(ctx, "Intentional $intentionalText", TextType.SmallBold, R.color.accent_mint)
            else -> null
        }
        val bal = Ui.card(ctx, "Chosen Life Balance", trailing = trailing)
        val c = Ui.BUCKET_COLORS
        bal.addView(StackBar(ctx, listOf(work to c[0], hobby to c[1], play to c[2], drift to c[3]), "No categorized activity recorded in this range yet."))
        bal.addView(legend(listOf("Work  ${Ui.hm(work)}" to c[0], "Hobby  ${Ui.hm(hobby)}" to c[1],
            "Fun  ${Ui.hm(play)}" to c[2], "Drift  ${Ui.hm(drift)}" to c[3]), 2), Ui.lp().apply { topMargin = ctx.px(6) })
        content.addView(bal)

        highlights(content, ps)
        recent(content, ps.optJSONArray("recent"))
    }

    private fun points(a: JSONArray?): List<DayPoint> = if (a == null) emptyList() else (0 until a.length()).map { DayPoint.from(a.getJSONObject(it)) }

    /** Rhythm & Highlights: only the facts this range has, so an empty range shows no card. */
    private fun highlights(content: LinearLayout, ps: JSONObject) {
        val ctx = host
        val out = mutableListOf<Triple<String, String, Int>>()
        val wins = ps.optInt("breakthroughs")
        if (wins > 0) out.add(Triple("5-minute breakthroughs", Ui.count(wins, "start", "starts") + " (${Ui.hm(ps.optLong("breakthrough_sec"))})", R.color.accent_mint))
        val qd = ps.optInt("quota_days")
        val qw = ps.optInt("quota_within")
        if (qd > 0) out.add(Triple("Within limits", "$qw of " + Ui.count(qd, "day", "days"), if (qw == qd) R.color.accent_mint else R.color.accent_cyan))
        val best = ps.optString("best_window")
        if (best.isNotEmpty()) out.add(Triple("Peak focus window", "$best (${ps.optInt("best_window_pct")}%)", R.color.accent_cyan))
        val habits = ps.optInt("habits"); val shelf = ps.optInt("shelf"); val off = ps.optInt("off_duty")
        if (habits > 0 || shelf > 0 || off > 0) {
            val anchor = ps.optString("top_anchor")
            val parts = listOfNotNull(
                if (habits > 0) Ui.count(habits, "habit", "habits") else null,
                if (shelf > 0) Ui.count(shelf, "shelf step", "shelf steps") else null,
                if (off > 0) "$off Off-Duty" else null
            )
            out.add(Triple(if (anchor.isEmpty()) "Habits and rest" else "Habits and rest ($anchor)", parts.joinToString(", "), R.color.text_primary))
        }
        if (out.isEmpty()) return
        val card = Ui.card(ctx, "Rhythm & Highlights")
        for ((label, value, color) in out) {
            val cell = Ui.vbox(ctx).apply {
                background = Ui.wellBg(ctx)
                setPadding(ctx.px(12), ctx.px(8), ctx.px(12), ctx.px(8))
                layoutParams = Ui.lp().apply { bottomMargin = ctx.px(Dims.ROW_GAP) }
            }
            cell.addView(Ui.line(ctx, label, TextType.Small, R.color.text_muted))
            cell.addView(Ui.text(ctx, value, TextType.Body, color).apply { setPadding(0, ctx.px(2), 0, 0) })
            card.addView(cell)
        }
        content.addView(card)
    }

    private fun recent(content: LinearLayout, a: JSONArray?) {
        val ctx = host
        val card = Ui.card(ctx, "Recent Sessions")
        val n = minOf(6, a?.length() ?: 0)
        if (n == 0 || a == null) {
            card.addView(Ui.placeholder(ctx, "No focus sessions yet", "Start a 5-minute or 25-minute block to build steady consistency.", "Go to Today") {
                host.selectTab(MainActivity.TAB_TODAY)
            })
            content.addView(card)
            return
        }
        for (i in 0 until n) {
            val w = a.getJSONObject(i)
            val trailing = mutableListOf<View>()
            if (w.optBoolean("extended")) trailing.add(Ui.pill(ctx, "5 min+", ctx.col(R.color.accent_mint)))
            else if (!w.optBoolean("completed")) trailing.add(Ui.pill(ctx, "Partial", ctx.col(R.color.text_secondary)))
            trailing.add(Ui.text(ctx, Ui.hm(w.optLong("dur")), TextType.Small, R.color.text_secondary).apply { fontFeatureSettings = "tnum" })
            card.addView(Ui.row(ctx, w.optString("title"), LucentCore.bucketLabel(w.optInt("bucket")), trailing))
        }
        content.addView(card)
    }

    // ---- Activity -----------------------------------------------------------------------------

    private fun categoryColor(cat: String, bucket: Int, afk: Boolean): Int = if (afk) AWAY_COLOR else Companion.categoryColor(host, cat, bucket)

    private fun shown(s: String) = if (s == "AFK") "Away" else s

    private fun activity(content: LinearLayout) {
        val ctx = host
        val field = LabeledField(ctx, null, "Filter apps, websites, or categories", filter)
        field.edit.imeOptions = EditorInfo.IME_ACTION_SEARCH
        field.edit.setOnEditorActionListener { _, id, _ ->
            if (id == EditorInfo.IME_ACTION_SEARCH) { filter = field.value; host.refresh(); true } else false
        }
        if (filter.isNotEmpty()) {
            val row = Ui.hbox(ctx).apply { gravity = Gravity.TOP }
            row.addView(field.view, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            row.addView(Ui.button(ctx, "×", Btn.Neutral, ButtonSize.Icon) { filter = ""; host.refresh() }
                .apply { contentDescription = "Clear filter" }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(8) })
            content.addView(row)
        } else {
            content.addView(field.view)
        }

        val a = JSONObject(LucentCore.nActivity(days, filter))
        kpiGrid(content, listOf(
            Kpi("Active time", Ui.hm(a.optLong("active")), R.color.text_primary),
            Kpi("Work & focus", Ui.hm(a.optLong("work")), R.color.accent_cyan),
            Kpi("Mindless drift", Ui.hm(a.optLong("drift")), R.color.accent_pink),
            Kpi("Away", Ui.hm(a.optLong("afk")), R.color.text_secondary)
        ))

        // Timeline
        val tl = a.optJSONArray("timeline") ?: JSONArray()
        val segs = (0 until tl.length()).map {
            val e = tl.getJSONObject(it)
            TimelineSeg(e.optLong("start"), e.optLong("end"), categoryColor(e.optString("category"), e.optInt("bucket"), e.optBoolean("afk")),
                shown(e.optString("category")))
        }
        val info = Ui.line(ctx, "App and website tracking", TextType.Small, R.color.text_muted)
        val card = Ui.card(ctx, "Activity Timeline", trailing = info)
        if (segs.isEmpty()) {
            card.addView(Ui.text(ctx, "Activity segments appear automatically when switching apps.", TextType.Small, R.color.text_muted).apply {
                background = Ui.wellBg(ctx)
                gravity = Gravity.CENTER
                setPadding(ctx.px(10), ctx.px(8), ctx.px(10), ctx.px(8))
            })
        } else {
            val strip = TimelineStrip(ctx, segs)
            strip.onSelect = { i ->
                if (i < 0) { info.text = "App and website tracking"; info.setTextColor(ctx.col(R.color.text_muted)) }
                else {
                    val s = segs[i]
                    info.text = "${s.label}    ${Ui.hm(s.end - s.start)}"
                    info.setTextColor(ctx.col(R.color.accent_cyan))
                }
            }
            card.addView(strip)
        }
        val c = Ui.BUCKET_COLORS
        card.addView(legend(listOf("Work" to c[0], "Hobby" to c[1], "Fun" to c[2], "Drift" to c[3], "Away" to AWAY_COLOR), 5),
            Ui.lp().apply { topMargin = ctx.px(6) })
        content.addView(card)

        // Categories
        val cats = a.optJSONArray("categories") ?: JSONArray()
        if (cats.length() > 0) {
            val cc = Ui.card(ctx, "Categories")
            val totalAct = maxOf(1L, a.optLong("active"))
            for (i in 0 until minOf(6, cats.length())) {
                val e = cats.getJSONObject(i)
                val secs = e.optLong("seconds")
                val pct = secs.toFloat() / totalAct
                val row = Ui.hbox(ctx).apply { setPadding(0, ctx.px(4), 0, ctx.px(4)) }
                row.addView(Ui.line(ctx, shown(e.optString("category")), TextType.Small), Ui.lp(ctx.px(104)))
                row.addView(MeterView(ctx, pct, categoryColor(e.optString("category"), e.optInt("bucket"), false)), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
                row.addView(Ui.text(ctx, "${Ui.hm(secs)} (${Math.round(pct * 100)}%)", TextType.Small, R.color.text_secondary).apply {
                    gravity = Gravity.END
                    fontFeatureSettings = "tnum"
                }, Ui.lp(ctx.px(104)))
                cc.addView(row)
            }
            content.addView(cc)
        }

        ranked(content, "Top Apps", a.optJSONArray("apps"), "No app activity yet", "Switch between apps to record active time.", true)
        ranked(content, "Top Websites", a.optJSONArray("domains"), "No website activity yet", "Sites open in a supported browser appear here automatically.", false)
        blocked(content)
    }

    /** What was blocked in this range, and why. */
    private fun blocked(content: LinearLayout) {
        val ctx = host
        val a = JSONArray(LucentCore.nBlocked(days))
        if (a.length() == 0) return
        val card = Ui.card(ctx, "Blocked Apps & Websites", trailing = if (a.length() > 8) Ui.text(ctx, "Last 8", TextType.Small, R.color.text_muted) else null)
        for (i in 0 until minOf(8, a.length())) {
            val b = a.getJSONObject(i)
            card.addView(Ui.row(ctx, b.optString("target"), b.optString("reason"), listOf(Ui.text(ctx, b.optString("time"), TextType.Small, R.color.text_muted))))
        }
        content.addView(card)
    }

    /** Ranked apps or sites; the category pill opens Categorize Activity for that item. */
    private fun ranked(content: LinearLayout, title: String, items: JSONArray?, emptyTitle: String, emptyBody: String, apps: Boolean) {
        val ctx = host
        val n = minOf(8, items?.length() ?: 0)
        val card = Ui.card(ctx, title, trailing = if (n > 0) Ui.text(ctx, "Tap category to edit", TextType.Small, R.color.text_muted) else null)
        if (n == 0 || items == null) {
            if (!LucentCore.settings.tracking) {
                card.addView(Ui.placeholder(ctx, "Tracking is off", "Turn it on to record active apps and websites.", "Turn On Tracking") {
                    LucentCore.saveSettings(JSONObject().put("tracking", true))
                    host.refresh()
                })
            } else {
                card.addView(Ui.placeholder(ctx, emptyTitle, emptyBody))
            }
            content.addView(card)
            return
        }
        val max = maxOf(1L, items.getJSONObject(0).optLong("seconds"))
        for (i in 0 until n) {
            val e = items.getJSONObject(i)
            val raw = e.optString("label")
            val name = if (apps) AppNames.label(ctx, raw) else shown(raw)
            val cat = e.optString("category")
            val color = categoryColor(cat, e.optInt("bucket"), false)
            val top = Ui.hbox(ctx)
            top.addView(Ui.line(ctx, name, TextType.Small), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            top.addView(Ui.pill(ctx, shown(cat), color).apply {
                background = Ui.ripple(ctx, Ui.round(ctx, (color and 0x00FFFFFF) or 0x2E000000, (color and 0x00FFFFFF) or 0x4D000000, 11f), 11f)
                setOnClickListener {
                    val rule = LucentCore.categoryRuleFor(raw, isSite = !apps)
                    // A new rule starts from the category shown on the pill
                    Dialogs.categoryRule(host, if (rule.id.isNotEmpty() || cat.isEmpty() || cat == "Uncategorized") rule
                        else rule.copy(category = cat, bucket = if (cat == DRIFT) 3 else e.optInt("bucket")))
                }
                contentDescription = "Category $cat for $name. Change"
                minHeight = ctx.px(32)
                gravity = Gravity.CENTER
            }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(8) })
            top.addView(Ui.text(ctx, Ui.hm(e.optLong("seconds")), TextType.Small, R.color.text_secondary).apply {
                gravity = Gravity.END
                fontFeatureSettings = "tnum"
            }, Ui.lp(ctx.px(72)))
            card.addView(top)
            card.addView(MeterView(ctx, e.optLong("seconds").toFloat() / max, color), Ui.lp().apply { topMargin = ctx.px(4); bottomMargin = ctx.px(10) })
        }
        content.addView(card)
    }

    // ---- Files --------------------------------------------------------------------------------

    private fun copyDigest() {
        val cm = host.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        cm.setPrimaryClip(ClipData.newPlainText("Lucent Coach Digest", LucentCore.nDigest(days)))
        host.toast("Coach digest copied to clipboard")
    }
}
