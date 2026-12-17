package com.lucent.app.ui

import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.lucent.app.LucentCore
import com.lucent.app.R
import com.lucent.app.alarm.ExactAlarmScheduler
import com.lucent.app.alarm.IntentLauncher
import java.util.Locale

/**
 * Today page (KDE HIG compliant: clean single-primary hero card, progressive disclosure,
 * conditional Free-Time Suggestion, and welcoming empty state).
 */
class TodayFragment(private val ctx: Context) {
    private var timerTextView: TextView? = null

    fun refreshTimerOnly() {
        val tv = timerTextView ?: return
        if (LucentCore.offDutyMode) {
            tv.text = ""
            return
        }
        val s = LucentCore.sessionState()
        tv.text = if (s.active) String.format(Locale.US, "%02d:%02d", s.remainingSec / 60, s.remainingSec % 60) else ""
    }

    fun createView(parent: ViewGroup): View {
        val dp = ctx.resources.displayMetrics.density
        val scroll = ScrollView(ctx).apply { overScrollMode = View.OVER_SCROLL_NEVER }
        val root = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding((14 * dp).toInt(), (12 * dp).toInt(), (14 * dp).toInt(), (16 * dp).toInt())
        }
        scroll.addView(root)

        fun rebuild() {
            root.removeAllViews()
            timerTextView = null
            val sess = LucentCore.sessionState()

            // 1. Hero Card
            val heroWrap = android.view.LayoutInflater.from(ctx).inflate(R.layout.fragment_today, root, false)
            val heroInner = (heroWrap as ScrollView).getChildAt(0) as LinearLayout
            val heroCard = heroInner.getChildAt(0) as LinearLayout
            heroInner.removeView(heroCard)

            val badgeTv = heroCard.findViewById<TextView>(R.id.today_strict_badge)
            val metaTv = heroCard.findViewById<TextView>(R.id.today_time_range)
            val titleTv = heroCard.findViewById<TextView>(R.id.today_title)
            val subTv = heroCard.findViewById<TextView>(R.id.today_dod)
            val primaryBtn = heroCard.findViewById<TextView>(R.id.today_verify_btn)
            val secondaryBtn = heroCard.findViewById<TextView>(R.id.today_pause_btn)
            val tertiaryBtn = heroCard.findViewById<TextView>(R.id.today_alert_btn)
            val timerTv = heroCard.findViewById<TextView>(R.id.today_timer)
            timerTextView = timerTv

            if (LucentCore.offDutyMode) {
                badgeTv.text = "Off-Duty"
                badgeTv.setTextColor(ctx.getColor(R.color.accent_mint))
                metaTv.text = ""
                timerTv.text = ""
                titleTv.text = "Off-Duty Mode"
                subTv.text = "Remaining work is parked for tomorrow."
                primaryBtn.text = "Resume Focus"
                primaryBtn.setBackgroundResource(R.drawable.btn_glass)
                primaryBtn.setOnClickListener {
                    LucentCore.offDutyMode = false
                    LucentCore.saveSettingsToDb()
                    ExactAlarmScheduler.updateSightlineNotification(ctx)
                    rebuild()
                }
                secondaryBtn.visibility = View.GONE
                tertiaryBtn.visibility = View.GONE
            } else if (sess.active) {
                badgeTv.text = sess.strictness
                badgeTv.setTextColor(ctx.getColor(R.color.accent_cyan))
                metaTv.text = when {
                    sess.tinyMode -> "${sess.bucket} (5 min)"
                    !sess.running -> "${sess.bucket} (Paused)"
                    else -> sess.bucket
                }
                timerTv.text = String.format(Locale.US, "%02d:%02d", sess.remainingSec / 60, sess.remainingSec % 60)
                titleTv.text = sess.title
                subTv.text = if (sess.tinyAction.isNotEmpty()) {
                    "First step: ${sess.tinyAction}"
                } else {
                    sess.launchTarget.ifEmpty { "Focus session in progress" }
                }

                if (sess.launchTarget.isNotEmpty()) {
                    primaryBtn.text = "Open Target"
                    primaryBtn.setBackgroundResource(R.drawable.btn_jewel)
                    primaryBtn.setOnClickListener {
                        if (!IntentLauncher.launch(ctx, sess.launchTarget)) {
                            Toast.makeText(ctx, "Could not open target. Check the link or app package.", Toast.LENGTH_SHORT).show()
                        }
                    }
                    tertiaryBtn.visibility = View.VISIBLE
                    tertiaryBtn.text = "Complete"
                    tertiaryBtn.setOnClickListener {
                        LucentCore.nativeCompleteActive()
                        LucentCore.reloadAll()
                        ExactAlarmScheduler.updateSightlineNotification(ctx)
                        ExactAlarmScheduler.scheduleNext(ctx)
                        rebuild()
                    }
                } else {
                    primaryBtn.text = "Complete Block"
                    primaryBtn.setBackgroundResource(R.drawable.btn_jewel)
                    primaryBtn.setOnClickListener {
                        LucentCore.nativeCompleteActive()
                        LucentCore.reloadAll()
                        ExactAlarmScheduler.updateSightlineNotification(ctx)
                        ExactAlarmScheduler.scheduleNext(ctx)
                        rebuild()
                    }
                    tertiaryBtn.visibility = View.VISIBLE
                    tertiaryBtn.text = "Adjust…"
                    tertiaryBtn.setOnClickListener { Overlays.showBarrierTriage(ctx, ::rebuild) }
                }

                secondaryBtn.visibility = View.VISIBLE
                secondaryBtn.text = if (sess.running) "Pause" else "Resume"
                secondaryBtn.setOnClickListener {
                    LucentCore.nativeTogglePause()
                    ExactAlarmScheduler.updateSightlineNotification(ctx)
                    rebuild()
                }
            } else {
                val nxt = LucentCore.nextAlarm()
                badgeTv.text = "Ready"
                badgeTv.setTextColor(ctx.getColor(R.color.accent_cyan))
                metaTv.text = ""
                timerTv.text = ""
                titleTv.text = if (LucentCore.tasks.isEmpty()) "Ready to Focus" else "Free Time"
                subTv.text = if (nxt != null) {
                    "Next: ${nxt.title} at ${nxt.reason}"
                } else {
                    "Schedule a focus block or start a 25-minute session."
                }
                primaryBtn.text = "Start 25 min"
                primaryBtn.setBackgroundResource(R.drawable.btn_jewel)
                primaryBtn.setOnClickListener {
                    LucentCore.startAdHoc("Focus Session", "Work on one small step", "", 0, 25, false)
                    ExactAlarmScheduler.updateSightlineNotification(ctx)
                    rebuild()
                }
                secondaryBtn.visibility = View.GONE
                tertiaryBtn.visibility = View.GONE
            }
            root.addView(heroCard)

            // 2. Today's Blocks Card
            val listCard = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundResource(R.drawable.bg_card)
                setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = (12 * dp).toInt() }
            }
            listCard.addView(TextView(ctx).apply {
                text = "Today’s Blocks"
                textSize = 14f
                setTextColor(ctx.getColor(R.color.text_primary))
                paint.isFakeBoldText = true
            })
            if (LucentCore.tasks.isEmpty()) {
                listCard.addView(TextView(ctx).apply {
                    text = "No blocks scheduled for today"
                    textSize = 13f
                    gravity = Gravity.CENTER
                    setTextColor(ctx.getColor(R.color.text_primary))
                    setPadding(0, (14 * dp).toInt(), 0, (4 * dp).toInt())
                })
                listCard.addView(TextView(ctx).apply {
                    text = "Add a time block in More → Schedule to receive an on-time reminder."
                    textSize = 12f
                    gravity = Gravity.CENTER
                    setTextColor(ctx.getColor(R.color.text_muted))
                    setPadding(0, 0, 0, (6 * dp).toInt())
                })
            } else {
                LucentCore.tasks.forEach { t ->
                    val row = LinearLayout(ctx).apply {
                        orientation = LinearLayout.HORIZONTAL
                        gravity = Gravity.CENTER_VERTICAL
                        setBackgroundResource(R.drawable.bg_well)
                        setPadding((10 * dp).toInt(), (9 * dp).toInt(), (10 * dp).toInt(), (9 * dp).toInt())
                        layoutParams = LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT,
                            LinearLayout.LayoutParams.WRAP_CONTENT
                        ).apply { topMargin = (8 * dp).toInt() }
                    }
                    row.addView(TextView(ctx).apply {
                        text = t.startTime
                        textSize = 12f
                        setTextColor(ctx.getColor(R.color.text_muted))
                        layoutParams = LinearLayout.LayoutParams((46 * dp).toInt(), LinearLayout.LayoutParams.WRAP_CONTENT)
                    })
                    row.addView(TextView(ctx).apply {
                        text = "${t.title}${if (t.completed) " ✓" else ""}"
                        textSize = 13f
                        paint.isFakeBoldText = t.active
                        setTextColor(ctx.getColor(if (t.completed) R.color.text_muted else R.color.text_primary))
                        layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                    })
                    if (!t.completed && t.active) {
                        row.addView(TextView(ctx).apply {
                            text = "Active"
                            textSize = 11.5f
                            setTextColor(ctx.getColor(R.color.accent_cyan))
                            setPadding((8 * dp).toInt(), (4 * dp).toInt(), (4 * dp).toInt(), (4 * dp).toInt())
                        })
                    } else if (!t.completed) {
                        row.addView(TextView(ctx).apply {
                            text = "5 min"
                            textSize = 11.5f
                            setTextColor(ctx.getColor(R.color.text_primary))
                            setBackgroundResource(R.drawable.btn_glass)
                            setPadding((9 * dp).toInt(), (5 * dp).toInt(), (9 * dp).toInt(), (5 * dp).toInt())
                            setOnClickListener {
                                LucentCore.startTask(t.id, true)
                                if (t.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, t.launchTarget)
                                ExactAlarmScheduler.updateSightlineNotification(ctx)
                                rebuild()
                            }
                        })
                        row.addView(TextView(ctx).apply {
                            text = "Start"
                            textSize = 11.5f
                            setTextColor(ctx.getColor(R.color.text_primary))
                            setBackgroundResource(R.drawable.btn_glass)
                            setPadding((10 * dp).toInt(), (5 * dp).toInt(), (10 * dp).toInt(), (5 * dp).toInt())
                            layoutParams = LinearLayout.LayoutParams(
                                LinearLayout.LayoutParams.WRAP_CONTENT,
                                LinearLayout.LayoutParams.WRAP_CONTENT
                            ).apply { marginStart = (6 * dp).toInt() }
                            setOnClickListener {
                                LucentCore.startTask(t.id, false)
                                if (t.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, t.launchTarget)
                                ExactAlarmScheduler.updateSightlineNotification(ctx)
                                rebuild()
                            }
                        })
                    }
                    listCard.addView(row)
                }
            }
            root.addView(listCard)

            // 3. Conditional Free-Time Suggestion Card (shown ONLY when shelf items exist)
            val pool = if (LucentCore.offDutyMode) {
                LucentCore.shelfItems.filter { it.kind != 0 }.ifEmpty { LucentCore.shelfItems }
            } else {
                LucentCore.shelfItems
            }
            if (pool.isNotEmpty()) {
                val sugCard = LinearLayout(ctx).apply {
                    orientation = LinearLayout.VERTICAL
                    setBackgroundResource(R.drawable.bg_card)
                    setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt())
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { topMargin = (12 * dp).toInt() }
                }
                if (LucentCore.suggestionHidden) {
                    sugCard.addView(TextView(ctx).apply {
                        text = "Free Time"
                        textSize = 14f
                        setTextColor(ctx.getColor(R.color.accent_mint))
                        paint.isFakeBoldText = true
                    })
                    sugCard.addView(TextView(ctx).apply {
                        text = "Show Suggestion"
                        textSize = 12f
                        gravity = Gravity.CENTER
                        setTextColor(ctx.getColor(R.color.text_primary))
                        setBackgroundResource(R.drawable.btn_glass)
                        setPadding((12 * dp).toInt(), (8 * dp).toInt(), (12 * dp).toInt(), (8 * dp).toInt())
                        layoutParams = LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.WRAP_CONTENT,
                            LinearLayout.LayoutParams.WRAP_CONTENT
                        ).apply { topMargin = (8 * dp).toInt() }
                        setOnClickListener { LucentCore.suggestionHidden = false; rebuild() }
                    })
                } else {
                    val item = pool[LucentCore.suggestionIndex % pool.size]
                    val headRow = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL }
                    headRow.addView(TextView(ctx).apply {
                        text = if (LucentCore.offDutyMode) "Optional Activity" else "Free-Time Suggestion"
                        textSize = 12f
                        setTextColor(ctx.getColor(R.color.accent_amber))
                        layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                    })
                    headRow.addView(TextView(ctx).apply {
                        text = "${item.estMinutes} min"
                        textSize = 12f
                        setTextColor(ctx.getColor(R.color.text_muted))
                    })
                    sugCard.addView(headRow)

                    val titleRow = LinearLayout(ctx).apply {
                        orientation = LinearLayout.HORIZONTAL
                        gravity = Gravity.CENTER_VERTICAL
                        setPadding(0, (4 * dp).toInt(), 0, 0)
                    }
                    titleRow.addView(TextView(ctx).apply {
                        text = item.title
                        textSize = 15f
                        paint.isFakeBoldText = true
                        setTextColor(ctx.getColor(R.color.text_primary))
                        layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                    })
                    if (item.progress.isNotEmpty()) {
                        titleRow.addView(TextView(ctx).apply {
                            text = item.progress
                            textSize = 11.5f
                            setTextColor(ctx.getColor(R.color.accent_cyan))
                            setBackgroundResource(R.drawable.btn_glass)
                            setPadding((8 * dp).toInt(), (2 * dp).toInt(), (8 * dp).toInt(), (2 * dp).toInt())
                        })
                    }
                    sugCard.addView(titleRow)

                    if (item.tinyAction.isNotEmpty()) {
                        sugCard.addView(TextView(ctx).apply {
                            text = item.tinyAction
                            textSize = 12f
                            setTextColor(ctx.getColor(R.color.text_muted))
                            setPadding(0, (2 * dp).toInt(), 0, 0)
                        })
                    }

                    val row = LinearLayout(ctx).apply {
                        orientation = LinearLayout.HORIZONTAL
                        layoutParams = LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT,
                            LinearLayout.LayoutParams.WRAP_CONTENT
                        ).apply { topMargin = (10 * dp).toInt() }
                    }
                    fun sbtn(l: String, fn: () -> Unit) = TextView(ctx).apply {
                        text = l
                        textSize = 12f
                        gravity = Gravity.CENTER
                        setTextColor(ctx.getColor(R.color.text_primary))
                        setBackgroundResource(R.drawable.btn_glass)
                        setPadding((10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt())
                        setOnClickListener { fn() }
                    }
                    row.addView(sbtn("Open") {
                        LucentCore.startAdHoc(item.title, item.tinyAction, item.launchTarget, if (item.kind == 0) 0 else 2, item.estMinutes, false)
                        if (item.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, item.launchTarget)
                        ExactAlarmScheduler.updateSightlineNotification(ctx)
                        rebuild()
                    }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
                    row.addView(sbtn("5 min") {
                        LucentCore.startAdHoc(item.title, item.tinyAction, item.launchTarget, if (item.kind == 0) 0 else 2, 5, true)
                        if (item.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, item.launchTarget)
                        ExactAlarmScheduler.updateSightlineNotification(ctx)
                        rebuild()
                    }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                    row.addView(sbtn("↻") { LucentCore.suggestionIndex++; rebuild() },
                        LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                    row.addView(sbtn("Hide") { LucentCore.suggestionHidden = true; rebuild() },
                        LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                    sugCard.addView(row)
                }
                root.addView(sugCard)
            }
        }

        rebuild()
        return scroll
    }
}
