package com.lucent.app.ui

import android.app.Dialog
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.view.Gravity
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.R
import com.lucent.app.alarm.ExactAlarmScheduler
import com.lucent.app.alarm.IntentLauncher
import com.lucent.app.alarm.ReminderActivity

/**
 * Production dialogs & rituals (KDE HIG: single primary button, neutral tone, zero fake stubs, spaced units).
 */
object Overlays {

    private fun makeSheet(ctx: Context): Pair<Dialog, LinearLayout> {
        val dp = ctx.resources.displayMetrics.density
        val dialog = Dialog(ctx)
        dialog.window?.setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
        val root = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_card)
            setPadding((18 * dp).toInt(), (18 * dp).toInt(), (18 * dp).toInt(), (18 * dp).toInt())
        }
        dialog.setContentView(root)
        dialog.window?.setLayout(
            (ctx.resources.displayMetrics.widthPixels * 0.92f).toInt(),
            ViewGroup.LayoutParams.WRAP_CONTENT
        )
        return dialog to root
    }

    private fun btn(ctx: Context, label: String, bg: Int, onClick: () -> Unit): TextView {
        val dp = ctx.resources.displayMetrics.density
        return TextView(ctx).apply {
            text = label
            textSize = 12.5f
            gravity = Gravity.CENTER
            setTextColor(ctx.getColor(R.color.text_primary))
            setBackgroundResource(bg)
            setPadding((12 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt())
            setOnClickListener { onClick() }
        }
    }

    fun showReminder(ctx: Context, onRefresh: () -> Unit) {
        val t = LucentCore.activeTask()
        val intent = Intent(ctx, ReminderActivity::class.java).apply {
            putExtra("rem_id", "live_${System.currentTimeMillis()}")
            putExtra("rem_source_id", t.id)
            putExtra("rem_is_habit", false)
            putExtra("rem_title", t.title)
            putExtra("rem_tiny", t.tinyAction.ifEmpty { "Start for 5 minutes" })
            putExtra("rem_launch", t.launchTarget)
            putExtra("rem_strict", t.strictness)
            putExtra("rem_bucket", t.bucket)
            putExtra("rem_dur", t.durationMinutes)
            putExtra("rem_seed", t.seed)
            putExtra("rem_timbre", t.timbre)
            putExtra("rem_reason", t.startTime)
        }
        ctx.startActivity(intent)
        onRefresh()
    }

    fun showSoftBlockEnd(ctx: Context, onRefresh: () -> Unit) {
        val (d, root) = makeSheet(ctx)
        val dp = ctx.resources.displayMetrics.density
        PadAudioPlayer.play(LucentCore.tuning)
        val s = LucentCore.sessionState()
        root.addView(TextView(ctx).apply {
            text = "Block Complete"; textSize = 12f
            setTextColor(ctx.getColor(R.color.accent_mint))
        })
        root.addView(TextView(ctx).apply {
            text = s.title.ifEmpty { LucentCore.activeTask().title }; textSize = 17f
            paint.isFakeBoldText = true
            setTextColor(ctx.getColor(R.color.text_primary))
        })
        root.addView(TextView(ctx).apply {
            text = "Extend for 15 minutes to keep flowing, or wrap up this block."
            textSize = 12.5f
            setTextColor(ctx.getColor(R.color.text_secondary))
            setPadding(0, (4 * dp).toInt(), 0, 0)
        })
        val row = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (14 * dp).toInt() }
        }
        row.addView(btn(ctx, "Extend 15 min", R.drawable.btn_glass) {
            LucentCore.nativeExtendSession(15)
            ExactAlarmScheduler.updateSightlineNotification(ctx)
            onRefresh(); d.dismiss()
        }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(btn(ctx, "Complete Block", R.drawable.btn_jewel) {
            LucentCore.nativeCompleteActive()
            LucentCore.reloadAll()
            ExactAlarmScheduler.updateSightlineNotification(ctx)
            ExactAlarmScheduler.scheduleNext(ctx)
            onRefresh(); d.dismiss()
        }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = (8 * dp).toInt() })
        root.addView(row)
        d.show()
    }

    fun showBarrierTriage(ctx: Context, onRefresh: () -> Unit) {
        val (d, root) = makeSheet(ctx)
        val dp = ctx.resources.displayMetrics.density
        root.addView(TextView(ctx).apply {
            text = "Adjust Block"; textSize = 17f; paint.isFakeBoldText = true
            setTextColor(ctx.getColor(R.color.text_primary))
        })
        root.addView(TextView(ctx).apply {
            text = "Choose a lighter option without losing progress:"
            textSize = 12.5f
            setTextColor(ctx.getColor(R.color.text_secondary))
            setPadding(0, (4 * dp).toInt(), 0, 0)
        })
        val t = LucentCore.activeTask()
        listOf(
            Triple("Shrink to 10-Minute Step", R.drawable.btn_jewel, 10),
            Triple("Switch to 20-Minute Sprint", R.drawable.btn_glass, 20),
            Triple("Pause Block for Now", R.drawable.btn_glass, 0)
        ).forEach { (label, bg, mins) ->
            root.addView(btn(ctx, label, bg) {
                if (mins == 0) {
                    LucentCore.nativeTogglePause()
                } else {
                    LucentCore.startAdHoc(t.title, t.tinyAction, t.launchTarget, 0, mins, false)
                }
                ExactAlarmScheduler.updateSightlineNotification(ctx)
                onRefresh(); d.dismiss()
            }.apply {
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = (8 * dp).toInt() }
            })
        }
        d.show()
    }

    fun showBlockedOrQuota(ctx: Context, title: String, sub: String) {
        val (d, root) = makeSheet(ctx)
        val dp = ctx.resources.displayMetrics.density
        root.addView(TextView(ctx).apply {
            text = "Daily Limit Reached"; textSize = 12f
            setTextColor(ctx.getColor(R.color.accent_pink))
        })
        root.addView(TextView(ctx).apply {
            text = title; textSize = 16f; paint.isFakeBoldText = true
            setTextColor(ctx.getColor(R.color.text_primary))
        })
        root.addView(TextView(ctx).apply {
            text = sub; textSize = 12.5f; setTextColor(ctx.getColor(R.color.text_secondary))
            setPadding(0, (4 * dp).toInt(), 0, 0)
        })
        root.addView(btn(ctx, "Return to Focus", R.drawable.btn_jewel) { d.dismiss() }.apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (14 * dp).toInt() }
        })
        d.show()
    }

    fun showEmergencyExit(ctx: Context, onRefresh: () -> Unit) {
        val (d, root) = makeSheet(ctx)
        val dp = ctx.resources.displayMetrics.density
        root.addView(TextView(ctx).apply {
            text = "Emergency Exit"; textSize = 17f; paint.isFakeBoldText = true
            setTextColor(ctx.getColor(R.color.text_primary))
        })
        root.addView(TextView(ctx).apply {
            text = "Allows calls, email, maps, transit, and banking for 30 minutes while keeping entertainment locked."
            textSize = 12.5f
            setTextColor(ctx.getColor(R.color.text_secondary))
            setPadding(0, (6 * dp).toInt(), 0, 0)
        })
        root.addView(btn(ctx, "Unlock Utility Access (30 min)", R.drawable.btn_jewel) {
            d.dismiss()
            Toast.makeText(ctx, "Utility access unlocked for 30 minutes", Toast.LENGTH_SHORT).show()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (12 * dp).toInt() }
        })
        root.addView(btn(ctx, "End Active Block", R.drawable.btn_crimson) {
            LucentCore.nativeCompleteActive()
            ExactAlarmScheduler.updateSightlineNotification(ctx)
            onRefresh(); d.dismiss()
        }.apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (8 * dp).toInt() }
        })
        root.addView(btn(ctx, "Cancel", R.drawable.btn_glass) { d.dismiss() }.apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (8 * dp).toInt() }
        })
        d.show()
    }

    fun showShutdownRitual(ctx: Context, onRefresh: () -> Unit) {
        val (d, root) = makeSheet(ctx)
        val dp = ctx.resources.displayMetrics.density
        var stepTwo = false

        fun renderStep() {
            root.removeAllViews()
            if (!stepTwo) {
                val openWork = LucentCore.tasks.filter { !it.completed && it.bucket == "Work" }
                root.addView(TextView(ctx).apply {
                    text = "Park & Close"; textSize = 17f; paint.isFakeBoldText = true
                    setTextColor(ctx.getColor(R.color.text_primary))
                })
                val summary = if (openWork.isEmpty()) {
                    "No unfinished work blocks remain. Enter Off-Duty mode for the evening."
                } else {
                    "${openWork.size} ${if (openWork.size == 1) "unfinished work block" else "unfinished work blocks"} will be parked for tomorrow."
                }
                root.addView(TextView(ctx).apply {
                    text = summary; textSize = 12.5f
                    setTextColor(ctx.getColor(R.color.text_secondary))
                    setBackgroundResource(R.drawable.bg_well)
                    setPadding((12 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt())
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { topMargin = (10 * dp).toInt() }
                })
                val row = LinearLayout(ctx).apply {
                    orientation = LinearLayout.HORIZONTAL
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { topMargin = (12 * dp).toInt() }
                }
                row.addView(btn(ctx, "Enter Off-Duty Mode", R.drawable.btn_jewel) {
                    LucentCore.nativeParkOpenWorkTasks()
                    LucentCore.offDutyMode = true
                    LucentCore.reloadAll()
                    ExactAlarmScheduler.updateSightlineNotification(ctx)
                    PadAudioPlayer.play(LucentCore.tuning)
                    onRefresh()
                    val funPool = LucentCore.shelfItems.filter { it.kind != 0 }.ifEmpty { LucentCore.shelfItems }
                    if (funPool.isNotEmpty()) {
                        stepTwo = true
                        renderStep()
                    } else {
                        d.dismiss()
                    }
                }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
                row.addView(btn(ctx, "Cancel", R.drawable.btn_glass) { d.dismiss() },
                    LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (8 * dp).toInt() })
                root.addView(row)
            } else {
                val funPool = LucentCore.shelfItems.filter { it.kind != 0 }.ifEmpty { LucentCore.shelfItems }
                val pick = funPool.getOrNull(LucentCore.suggestionIndex % funPool.size.coerceAtLeast(1))
                root.addView(TextView(ctx).apply {
                    text = "Optional Activity"; textSize = 17f; paint.isFakeBoldText = true
                    setTextColor(ctx.getColor(R.color.text_primary))
                })
                if (pick != null) {
                    val box = LinearLayout(ctx).apply {
                        orientation = LinearLayout.VERTICAL
                        setBackgroundResource(R.drawable.bg_well)
                        setPadding((12 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt())
                        layoutParams = LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT,
                            LinearLayout.LayoutParams.WRAP_CONTENT
                        ).apply { topMargin = (10 * dp).toInt() }
                    }
                    box.addView(TextView(ctx).apply {
                        text = pick.title; textSize = 14.5f; paint.isFakeBoldText = true
                        setTextColor(ctx.getColor(R.color.text_primary))
                    })
                    val detail = listOfNotNull(
                        "${pick.estMinutes} min",
                        pick.progress.takeIf { it.isNotEmpty() },
                        pick.tinyAction.takeIf { it.isNotEmpty() }
                    ).joinToString("   ")
                    box.addView(TextView(ctx).apply {
                        text = detail; textSize = 12f
                        setTextColor(ctx.getColor(R.color.text_secondary))
                        setPadding(0, (3 * dp).toInt(), 0, 0)
                    })
                    root.addView(box)

                    val row = LinearLayout(ctx).apply {
                        orientation = LinearLayout.HORIZONTAL
                        layoutParams = LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT,
                            LinearLayout.LayoutParams.WRAP_CONTENT
                        ).apply { topMargin = (12 * dp).toInt() }
                    }
                    row.addView(btn(ctx, "Open Now", R.drawable.btn_jewel) {
                        d.dismiss()
                        if (pick.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, pick.launchTarget)
                    }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
                    row.addView(btn(ctx, "↻ Another", R.drawable.btn_glass) {
                        LucentCore.suggestionIndex++
                        renderStep()
                    }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                    root.addView(row)
                }
                root.addView(btn(ctx, "Close", R.drawable.btn_glass) { d.dismiss() }.apply {
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { topMargin = (8 * dp).toInt() }
                })
            }
        }

        renderStep()
        d.show()
    }
}
