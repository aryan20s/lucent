package com.lucent.app.ui

import android.content.Intent
import android.provider.Settings
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.service.Ai
import com.lucent.app.service.LucentGuardService
import org.json.JSONObject

/** Guard & Quotas: setup, the app in front, daily service quotas, and the rule tester. */
class GuardPage(host: MainActivity) : Page(host) {
    companion object {
        private var testQuery = ""
        private var testResult = ""
        private var testAllowed = false
    }

    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        content.addView(Ui.pageHeader(ctx, "Guard & Quotas", listOf(
            Ui.button(ctx, "Add Limit…", Btn.Primary) { Dialogs.limit(host, null) }
        )))
        val set = LucentCore.settings
        val status = JSONObject(LucentCore.nGuardStatus())

        // Tracking and blocking need the accessibility service; without it nothing here works
        if ((set.tracking || set.enforcement) && !LucentCore.qaMode && !LucentGuardService.isEnabled(ctx)) {
            val card = Ui.card(ctx)
            card.addView(Ui.placeholder(ctx, "App guard is off",
                "Turn on Lucent in Accessibility settings to track apps and websites and enforce limits.", "Open Accessibility Settings") {
                runCatching { ctx.startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) }
            })
            content.addView(card)
        }

        val left = status.optInt("utility_left")
        if (left > 0) content.addView(Ui.inlineMessage(ctx, "Utility access unlocked (${maxOf(1, (left + 59) / 60)} min remaining)"))

        // The app in front, as the guard last saw it
        val fg = Ui.card(ctx)
        val head = Ui.hbox(ctx)
        head.addView(Ui.text(ctx, "Active App", TextType.Small, R.color.accent_cyan), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        val domain = status.optString("domain")
        val app = status.optString("app")
        val meta = listOf(domain, app).filter { it.isNotEmpty() }.joinToString("    ")
        if (meta.isNotEmpty()) head.addView(Ui.line(ctx, meta, TextType.Small, R.color.text_muted), Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        fg.addView(head)
        val label = status.optString("label").ifEmpty { if (status.optInt("age", -1) < 0) "Nothing recorded yet" else app }
        fg.addView(Ui.text(ctx, label, TextType.Body).apply { setPadding(0, ctx.px(4), 0, 0) })
        // Which limit this app counts toward, and by which rule
        val counts = status.optString("counts")
        if (counts.isNotEmpty()) fg.addView(Ui.line(ctx, counts, TextType.Small, R.color.text_secondary).apply { setPadding(0, ctx.px(2), 0, 0) })
        if (status.optBoolean("blocked") && status.optString("reason").isNotEmpty()) {
            fg.addView(Ui.text(ctx, status.optString("reason"), TextType.Small, R.color.accent_pink).apply { setPadding(0, ctx.px(4), 0, 0) })
        }
        content.addView(fg)

        content.addView(quotasCard())
        content.addView(testerCard(status.optInt("cache_size")))
        return scroll
    }

    private fun quotasCard(): View {
        val ctx = host
        val services = LucentCore.services()
        val reset = String.format(java.util.Locale.US, "Resets at %02d:00", LucentCore.settings.resetHour)
        val card = Ui.card(ctx, "Daily Service Quotas", trailing = Ui.text(ctx, reset, TextType.Small, R.color.text_muted))
        if (services.isEmpty()) {
            card.addView(Ui.placeholder(ctx, "No service limits configured", "Set a daily minute quota for distracting sites or apps.", "Add Limit…") {
                Dialogs.limit(host, null)
            })
            return card
        }
        for (g in services) {
            val always = g.limitSec <= 0
            val over = always || g.usedSec >= g.limitSec
            val row = Ui.vbox(ctx).apply {
                background = Ui.ripple(ctx, if (over) Ui.round(ctx, 0x24FF9CB0, 0x55FF9CB0, Dims.RADIUS) else Ui.wellBg(ctx))
                setPadding(ctx.px(12), ctx.px(10), ctx.px(12), ctx.px(12))
                setOnClickListener { Dialogs.limit(host, g) }
                layoutParams = Ui.lp().apply { bottomMargin = ctx.px(Dims.ROW_GAP) }
                contentDescription = "${g.name}. Edit"
            }
            val top = Ui.hbox(ctx)
            top.addView(Ui.line(ctx, g.name, TextType.BodyBold), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            val usage = if (always) "Blocked" else "${g.usedSec / 60} / ${g.limitSec / 60} min"
            top.addView(Ui.text(ctx, usage, TextType.SmallBold, if (over) R.color.accent_pink else R.color.accent_mint)
                .apply { fontFeatureSettings = "tnum" })
            row.addView(top)
            // What counted today and why, or the rules while nothing has
            row.addView(Ui.line(ctx, g.subtitle, TextType.Small, R.color.text_muted).apply { setPadding(0, ctx.px(2), 0, 0) })
            if (!always && g.checkinSec > 0) {
                row.addView(Ui.line(ctx, "Check-in every ${g.checkinSec / 60} min", TextType.Small, R.color.text_muted)
                    .apply { setPadding(0, ctx.px(2), 0, 0) })
            }
            row.addView(View(ctx), Ui.lp(ViewGroup.LayoutParams.MATCH_PARENT, ctx.px(8)))
            val frac = if (always) 1f else (g.usedSec.toFloat() / maxOf(1, g.limitSec)).coerceIn(0f, 1f)
            row.addView(MeterView(ctx, frac, ctx.col(if (over) R.color.accent_pink else R.color.accent_mint)))
            card.addView(row)
        }
        return card
    }

    private fun testerCard(cached: Int): View {
        val ctx = host
        val ai = Ai.available(ctx)
        val stat = (if (ai) "Local rules & Gemini" else "Local rules & quotas") + if (cached > 0) "  ($cached cached)" else ""
        val card = Ui.card(ctx, "Test Rule Matching", trailing = Ui.text(ctx, stat, TextType.Small, R.color.text_muted))
        val field = LabeledField(ctx, null, "An app, domain, or title (e.g. com.discord or x.com)", testQuery,
            android.text.InputType.TYPE_CLASS_TEXT or android.text.InputType.TYPE_TEXT_VARIATION_URI)
        field.edit.imeOptions = EditorInfo.IME_ACTION_DONE
        val row = Ui.hbox(ctx).apply { gravity = android.view.Gravity.TOP }
        row.addView(field.view, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { bottomMargin = 0 })
        val check = {
            testQuery = field.value
            if (testQuery.isEmpty()) {
                host.toast("Enter an app name, domain, or title first.")
            } else {
                val r = JSONObject(LucentCore.nTestRule(testQuery, ai))
                testAllowed = r.optBoolean("allowed")
                testResult = r.optString("reason")
                val req = r.optJSONObject("ai")
                if (req != null) {
                    testResult += " (checking Gemini…)"
                    Ai.tier3(ctx, req) { res ->
                        testAllowed = res.optBoolean("allowed")
                        testResult = res.optString("text")
                        host.refresh()
                    }
                }
                host.refresh()
            }
        }
        field.edit.setOnEditorActionListener { _, id, _ -> if (id == EditorInfo.IME_ACTION_DONE) { check(); true } else false }
        row.addView(Ui.button(ctx, "Check", size = ButtonSize.Regular) { check() }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = ctx.px(Dims.BTN_GAP) })
        card.addView(row)
        if (testResult.isNotEmpty()) {
            card.addView(Ui.inlineMessage(ctx, testResult, if (testAllowed) R.color.accent_mint else R.color.accent_pink).apply {
                layoutParams = Ui.lp().apply { topMargin = ctx.px(12) }
            })
        }
        return card
    }
}
