package com.lucent.app.ui

import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.R
import com.lucent.app.alarm.ExactAlarmScheduler

/**
 * More tab host: Schedule (Time Blocks + Warm Pad Cue) | Settings (Production-only, KDE HIG Switch controls).
 */
class MorePagesFragment(private val ctx: Context) {

    fun createView(parent: ViewGroup): View {
        val dp = ctx.resources.displayMetrics.density
        val scroll = ScrollView(ctx).apply { overScrollMode = View.OVER_SCROLL_NEVER }
        val root = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (16 * dp).toInt())
        }
        scroll.addView(root)

        val tabsRow = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL }
        val slot = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (12 * dp).toInt() }
        }
        root.addView(tabsRow)
        root.addView(slot)

        val names = arrayOf("Schedule", "Settings")
        val tabBtns = mutableListOf<TextView>()

        fun show(idx: Int) {
            tabBtns.forEachIndexed { i, tv ->
                tv.setBackgroundResource(if (i == idx) R.drawable.btn_jewel else R.drawable.btn_glass)
            }
            slot.removeAllViews()
            if (idx == 0) slot.addView(CalendarFragment(ctx).createView(slot))
            else buildSettings(slot)
        }

        names.forEachIndexed { i, n ->
            val tv = TextView(ctx).apply {
                text = n
                textSize = 12.5f
                gravity = Gravity.CENTER
                setTextColor(ctx.getColor(R.color.text_primary))
                setBackgroundResource(if (i == 0) R.drawable.btn_jewel else R.drawable.btn_glass)
                setPadding(0, (8 * dp).toInt(), 0, (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                    if (i > 0) marginStart = (8 * dp).toInt()
                }
                setOnClickListener { show(i) }
            }
            tabBtns.add(tv)
            tabsRow.addView(tv)
        }
        show(0)
        return scroll
    }

    private fun buildSettings(slot: LinearLayout) {
        val dp = ctx.resources.displayMetrics.density
        val c = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_card)
            setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt())
        }
        c.addView(TextView(ctx).apply {
            text = "Settings"
            textSize = 15f
            paint.isFakeBoldText = true
            setTextColor(ctx.getColor(R.color.text_primary))
        })

        // KDE HIG: Use a real Switch for instant-apply boolean settings
        run {
            val row = LinearLayout(ctx).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setBackgroundResource(R.drawable.bg_well)
                setPadding((12 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = (10 * dp).toInt() }
            }
            val textCol = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            }
            textCol.addView(TextView(ctx).apply {
                text = "Show sightline notification"
                textSize = 13f
                setTextColor(ctx.getColor(R.color.text_primary))
            })
            textCol.addView(TextView(ctx).apply {
                text = "Show a silent notification when a block is active or starts within 5 minutes"
                textSize = 11.5f
                setTextColor(ctx.getColor(R.color.text_muted))
            })
            val sw = Switch(ctx).apply {
                isChecked = LucentCore.sightlineEnabled
                setOnCheckedChangeListener { _, checked ->
                    LucentCore.sightlineEnabled = checked
                    LucentCore.saveSettingsToDb()
                    ExactAlarmScheduler.updateSightlineNotification(ctx)
                }
            }
            row.addView(textCol)
            row.addView(sw)
            c.addView(row)
        }

        fun addSystemRow(label: String, sub: String, statusText: String, granted: Boolean, onClick: () -> Unit) {
            val row = LinearLayout(ctx).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setBackgroundResource(R.drawable.bg_well)
                setPadding((12 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = (8 * dp).toInt() }
            }
            val textCol = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            }
            textCol.addView(TextView(ctx).apply {
                text = label
                textSize = 13f
                setTextColor(ctx.getColor(R.color.text_primary))
            })
            textCol.addView(TextView(ctx).apply {
                text = sub
                textSize = 11.5f
                setTextColor(ctx.getColor(R.color.text_muted))
            })
            val btn = TextView(ctx).apply {
                text = statusText
                textSize = 12f
                setTextColor(ctx.getColor(if (granted) R.color.accent_mint else R.color.text_primary))
                setBackgroundResource(R.drawable.btn_glass)
                setPadding((12 * dp).toInt(), (6 * dp).toInt(), (12 * dp).toInt(), (6 * dp).toInt())
                setOnClickListener { onClick() }
            }
            row.addView(textCol)
            row.addView(btn)
            c.addView(row)
        }

        val exactOk = ExactAlarmScheduler.canScheduleExact(ctx)
        addSystemRow(
            "Exact reminder alarms",
            "Deliver scheduled reminders on time even when the screen is locked",
            if (exactOk) "Allowed" else "Allow…",
            exactOk
        ) {
            ExactAlarmScheduler.openExactAlarmSettings(ctx)
        }

        val batOk = ExactAlarmScheduler.isBatteryOptimizationIgnored(ctx)
        addSystemRow(
            "Unrestricted background timing",
            "Prevent battery saver from delaying scheduled reminders",
            if (batOk) "Enabled" else "Configure…",
            batOk
        ) {
            ExactAlarmScheduler.openBatteryOptimizationSettings(ctx)
        }

        c.addView(TextView(ctx).apply {
            text = "Daily reset time: 04:00"
            textSize = 12f
            setTextColor(ctx.getColor(R.color.text_muted))
            setPadding(0, (12 * dp).toInt(), 0, 0)
        })
        slot.addView(c)
    }
}
