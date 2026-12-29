package com.lucent.app.ui

import android.content.Intent
import android.provider.Settings
import android.text.Editable
import android.text.InputType
import android.text.TextWatcher
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.LinearLayout
import android.widget.PopupMenu
import com.lucent.app.CategoryRow
import com.lucent.app.CategoryView
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.service.LucentGuardService
import org.json.JSONObject

/**
 * Statistics > Categories: every category rule with its daily limit in one searchable list, and what none
 * of them covers.
 * The rows, their order and the totals come from the core, as on the desktop.
 */
class CategoriesTab(private val host: MainActivity, content: LinearLayout) {
    companion object {
        private var search = ""
        private var bucket = 0 // 0 all, then Work, Hobby, Fun, Drift
        private var limited = false // only rules with a daily limit
        private var sort = 0 // SORTS
        private var descending = true
        private var looseOpen = false
        private val BUCKETS = listOf("Work", "Hobby", "Fun", "Drift")
        private val SORTS = listOf("Usage", "Name", "Category")
        private const val LOOSE_SHOWN = 1
    }

    private val list = Ui.vbox(host)
    private val bucketSeg = Segmented(host, listOf("All") + BUCKETS, bucket) { bucket = it; fill() }
    private val sortButton = Ui.button(host, "") {}
    private val orderButton = Ui.button(host, "", size = ButtonSize.Icon) { descending = !descending; fill() }
    private val limitedButton = Ui.button(host, "With a limit") { limited = !limited; fill() }
    private val clear = Ui.button(host, "×", Btn.Flat, ButtonSize.Icon) { field.edit.setText("") }.apply { contentDescription = "Clear search" }
    private val field: LabeledField = LabeledField(host, null, "Search rules, apps, or websites", search,
        InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI, trailing = clear)

    /** Never offered as uncategorized: home screens and Android's own, and browsers without a page. */
    private val skip: Set<String> by lazy {
        val home = Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME)
        @Suppress("DEPRECATION")
        val homes = runCatching { host.packageManager.queryIntentActivities(home, 0).map { it.activityInfo.packageName } }.getOrDefault(emptyList())
        homes.toSet() + Browsers.URL_BAR_IDS.keys + setOf("com.android.systemui", "android", host.packageName)
    }

    private val limitedOff = limitedButton.background

    init {
        field.edit.imeOptions = EditorInfo.IME_ACTION_DONE
        field.edit.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) { search = field.value; fill() }
        })
        content.addView(field.view.apply { layoutParams = Ui.lp().apply { bottomMargin = host.px(8) } })
        content.addView(bucketSeg.apply { layoutParams = Ui.lp().apply { bottomMargin = host.px(8) } })
        sortButton.setOnClickListener { anchor ->
            val menu = PopupMenu(host, anchor)
            SORTS.forEachIndexed { i, s -> menu.menu.add(0, i, i, s) }
            menu.setOnMenuItemClickListener {
                sort = it.itemId
                descending = sort == 0 // the most used first; names and categories from A
                fill()
                true
            }
            menu.show()
        }
        val order = Ui.hbox(host)
        order.addView(sortButton, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        order.addView(orderButton, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = host.px(6) })
        order.addView(limitedButton, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = host.px(6) })
        content.addView(order, Ui.lp().apply { bottomMargin = host.px(Dims.CARD_GAP) })
        content.addView(list)
        fill(fresh = true)
    }

    private fun fill(fresh: Boolean = false) {
        clear.visibility = if (search.isEmpty()) View.GONE else View.VISIBLE
        sortButton.text = "Sort: ${SORTS[sort]} ▾"
        orderButton.text = if (descending) "↓" else "↑"
        orderButton.contentDescription = if (descending) "Descending. Switch to ascending" else "Ascending. Switch to descending"
        limitedButton.isSelected = limited
        limitedButton.background = if (limited) Ui.gradient(host, 0xB854AEFF.toInt(), 0xC4226EE0.toInt(), 0x88B2E4FF.toInt(), Dims.RADIUS) else limitedOff
        val v = LucentCore.categoryView(search, bucket - 1, limited, sort, descending, skip, fresh)
        list.removeAllViews()
        if (search.isEmpty()) guardOff()?.let { list.addView(it) }
        if (search.isEmpty() && bucket == 0 && !limited) lastUsed()?.let { list.addView(it) }
        if (v.loose.isNotEmpty()) list.addView(uncategorized(v))
        if (v.rows.isEmpty()) {
            val card = Ui.card(host)
            card.addView(if (v.total == 0) Ui.placeholder(host, "No category rules", "Rules sort apps and websites into Work, Hobby, Fun, and Drift, and can limit them.", "Add Rule…") {
                Dialogs.categoryRule(host, null)
            } else Ui.placeholder(host, "No rules match", "Try another word or filter.", "Clear Search and Filters") {
                bucketSeg.select(0, false); bucket = 0
                limited = false
                if (search.isEmpty()) fill() else field.edit.setText("")
            })
            list.addView(card)
        }
        v.rows.forEach { list.addView(row(it)) }
    }

    /** Tracking and limits need the accessibility service; without it nothing here works. */
    private fun guardOff(): View? {
        val set = LucentCore.settings
        if (!(set.tracking || set.enforcement) || LucentCore.qaMode || LucentGuardService.isEnabled(host)) return null
        val card = Ui.card(host)
        card.addView(Ui.placeholder(host, "App guard is off",
            "Turn on Lucent in Accessibility settings to track apps and websites and enforce limits.", "Open Accessibility Settings") {
            runCatching { host.startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) }
        })
        return card
    }

    /** The last app or site used, and the rule it falls under. */
    private fun lastUsed(): View? {
        val s = JSONObject(LucentCore.nGuardStatus())
        val covered = s.optString("covered")
        if (covered.isEmpty()) return null
        val name = s.optString("domain").ifEmpty { s.optString("label").ifEmpty { s.optString("app") } }
        return Ui.text(host, "Last used: $name $covered", TextType.Small, R.color.text_secondary).apply {
            setPadding(host.px(2), 0, host.px(2), 0)
            layoutParams = Ui.lp().apply { bottomMargin = host.px(Dims.CARD_GAP) }
        }
    }

    private fun row(item: CategoryRow): View {
        val r = item.rule
        val seconds = item.seconds
        val box = Ui.vbox(host).apply {
            background = Ui.ripple(host, Ui.cardBg(host), Dims.CARD_RADIUS)
            setPadding(host.px(14), host.px(12), host.px(14), host.px(12))
            setOnClickListener { Dialogs.categoryRule(host, r) }
            contentDescription = "${r.name}, ${r.category}. Edit"
            layoutParams = Ui.lp().apply { bottomMargin = host.px(Dims.ROW_GAP) }
        }
        val head = Ui.hbox(host)
        head.addView(Ui.line(host, r.name, TextType.BodyBold), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(Ui.gapStart(Ui.pill(host, r.category, StatsPage.categoryColor(host, r.category, r.bucket)), host, 8))
        box.addView(head)
        box.addView(Ui.text(host, r.matches, TextType.Small, R.color.text_muted).apply {
            maxLines = 2
            ellipsize = android.text.TextUtils.TruncateAt.END
            setPadding(0, host.px(4), 0, 0)
        })
        if (r.exclusions.isNotEmpty()) box.addView(Ui.line(host, r.exclusions, TextType.Small, R.color.text_muted).apply { setPadding(0, host.px(2), 0, 0) })
        val foot = Ui.hbox(host).apply { setPadding(0, host.px(6), 0, 0) }
        foot.addView(Ui.text(host, if (seconds >= 60) Ui.hm(seconds) + " in 7 days" else "Not used in 7 days", TextType.Small, R.color.text_secondary)
            .apply { fontFeatureSettings = "tnum" }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        if (r.hasLimit && r.allowOffDuty && LucentCore.settings.offDuty) {
            foot.addView(Ui.text(host, "Off until " + LucentCore.settings.resetTime, TextType.SmallBold, R.color.accent_cyan))
        } else if (r.hasLimit) {
            val always = r.limitSec == 0
            val over = item.usedSec >= r.limitSec
            val color = if (over) R.color.accent_pink else R.color.accent_mint
            foot.addView(Ui.text(host, if (always) "Blocked" else "${item.usedSec / 60} / ${r.limitSec / 60} min", TextType.SmallBold, color)
                .apply { fontFeatureSettings = "tnum" })
            box.addView(View(host), Ui.lp(ViewGroup.LayoutParams.MATCH_PARENT, host.px(8)))
            box.addView(MeterView(host, if (always) 1f else (item.usedSec.toFloat() / r.limitSec).coerceIn(0f, 1f), host.col(color),
                usedSec = if (always) 0L else item.usedSec, limitSec = r.limitSec.toLong(), stepSec = if (always) 0 else r.checkinSec))
        }
        box.addView(foot)
        return box
    }

    /** One tap puts an app or site in a bucket. */
    private fun uncategorized(v: CategoryView): View {
        val card = Ui.card(host, "Not Categorized Yet", trailing = Ui.text(host, Ui.hm(v.looseSeconds) + " in 7 days", TextType.Small, R.color.text_muted))
        val shown = if (looseOpen) v.loose else v.loose.take(LOOSE_SHOWN)
        shown.forEachIndexed { i, u ->
            val name = if (u.isSite) u.label else AppNames.label(host, u.label)
            val head = Ui.hbox(host).apply { if (i > 0) setPadding(0, host.px(12), 0, 0) }
            head.addView(Ui.line(host, name, TextType.Body), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            head.addView(Ui.gapStart(Ui.text(host, Ui.hm(u.seconds), TextType.Small, R.color.text_muted), host, 8))
            card.addView(head)
            val buttons = Ui.hbox(host)
            BUCKETS.forEachIndexed { b, label ->
                buttons.addView(Ui.button(host, label, size = ButtonSize.Icon) {
                    val category = LucentCore.nCategorize(u.label, u.isSite, b)
                    if (category.isEmpty()) return@button
                    host.changed()
                    host.toast("$name is now $category") { if (LucentCore.nUndo()) host.changed() }
                }.apply {
                    textSize = ButtonSize.Compact.textSp
                    setTextColor(Ui.BUCKET_COLORS[b])
                    contentDescription = "Put $name in $label"
                }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { if (b > 0) marginStart = host.px(6) })
            }
            card.addView(buttons, Ui.lp().apply { topMargin = host.px(6) })
        }
        if (v.loose.size > LOOSE_SHOWN) {
            card.addView(Ui.buttonRow(host, listOf(Ui.button(host, if (looseOpen) "Show Fewer" else "Show All ${v.loose.size}", Btn.Flat) {
                looseOpen = !looseOpen
                fill()
            })), Ui.lp().apply { topMargin = host.px(6) })
        }
        return card
    }
}
