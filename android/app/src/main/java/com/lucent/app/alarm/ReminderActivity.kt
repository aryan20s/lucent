package com.lucent.app.alarm

import android.app.Activity
import android.app.KeyguardManager
import android.app.NotificationManager
import android.content.Context
import android.graphics.Typeface
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.WindowManager
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.R
import com.lucent.app.ReminderData

/**
 * Dedicated full-screen undismissable lockscreen reminder Activity.
 * Wakes the screen cleanly via setShowWhenLocked/setTurnScreenOn, loops the C++ warm pad cue
 * every 8.5s until acknowledged, blocks Back unless Testing Mode is ON, and supports 1-tap
 * Auto-Launch + Just 5 Min Tiny Mode across Gentle / Focused / Lockdown.
 */
class ReminderActivity : Activity() {

    private val handler = Handler(Looper.getMainLooper())
    private var padLoopActive = true
    private lateinit var reminder: ReminderData

    private val padLoopRunnable = object : Runnable {
        override fun run() {
            if (!padLoopActive) return
            val cfg = LucentCore.tuning.copy(seed = reminder.seed, timbre = reminder.timbre)
            PadAudioPlayer.play(cfg)
            handler.postDelayed(this, 8500L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        LucentCore.ensureInit(this)

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        } else {
            @Suppress("DEPRECATION")
            window.addFlags(
                WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED or
                    WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON or
                    WindowManager.LayoutParams.FLAG_DISMISS_KEYGUARD
            )
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        reminder = ReminderData(
            id = intent.getStringExtra("rem_id") ?: "rem_now",
            sourceId = intent.getStringExtra("rem_source_id") ?: "",
            isHabit = intent.getBooleanExtra("rem_is_habit", false),
            title = intent.getStringExtra("rem_title") ?: LucentCore.activeTask().title,
            tinyAction = intent.getStringExtra("rem_tiny") ?: "Start for 5 minutes",
            launchTarget = intent.getStringExtra("rem_launch") ?: "",
            strictness = intent.getStringExtra("rem_strict") ?: "Focused",
            bucket = intent.getStringExtra("rem_bucket") ?: "Work",
            durationMinutes = intent.getIntExtra("rem_dur", 25),
            seed = intent.getStringExtra("rem_seed") ?: LucentCore.tuning.seed,
            timbre = intent.getIntExtra("rem_timbre", LucentCore.tuning.timbre),
            reason = intent.getStringExtra("rem_reason") ?: "",
            fireEpochSec = System.currentTimeMillis() / 1000L
        )

        val dp = resources.displayMetrics.density
        val stage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundResource(R.drawable.bg_stage)
            setPadding((22 * dp).toInt(), (24 * dp).toInt(), (22 * dp).toInt(), (24 * dp).toInt())
        }

        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_card)
            setPadding((20 * dp).toInt(), (20 * dp).toInt(), (20 * dp).toInt(), (20 * dp).toInt())
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
        }

        val headerRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        headerRow.addView(TextView(this).apply {
            text = reminder.strictness
            textSize = 12f
            paint.isFakeBoldText = true
            setTextColor(getColor(R.color.accent_cyan))
            setBackgroundResource(R.drawable.btn_glass)
            setPadding((10 * dp).toInt(), (3 * dp).toInt(), (10 * dp).toInt(), (3 * dp).toInt())
        })
        if (reminder.reason.isNotEmpty()) {
            headerRow.addView(TextView(this).apply {
                text = reminder.reason
                textSize = 12f
                setTextColor(getColor(R.color.text_secondary))
                setPadding((10 * dp).toInt(), 0, 0, 0)
            })
        }
        card.addView(headerRow)

        card.addView(TextView(this).apply {
            text = reminder.title
            textSize = 21f
            setTextColor(getColor(R.color.text_primary))
            setPadding(0, (8 * dp).toInt(), 0, (10 * dp).toInt())
        })

        val well = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_well)
            setPadding((14 * dp).toInt(), (12 * dp).toInt(), (14 * dp).toInt(), (12 * dp).toInt())
        }
        well.addView(TextView(this).apply {
            text = "First 5 min: ${reminder.tinyAction}"
            textSize = 13f
            setTextColor(getColor(R.color.text_secondary))
        })
        if (reminder.launchTarget.isNotEmpty()) {
            well.addView(TextView(this).apply {
                text = "Opens: ${reminder.launchTarget}"
                textSize = 12f
                typeface = Typeface.MONOSPACE
                setTextColor(getColor(R.color.accent_cyan))
                setPadding(0, (4 * dp).toInt(), 0, 0)
            })
        }
        card.addView(well)

        fun actionBtn(label: String, bg: Int, onClick: () -> Unit): TextView = TextView(this).apply {
            text = label
            textSize = 13.5f
            gravity = Gravity.CENTER
            setTextColor(getColor(R.color.text_primary))
            setBackgroundResource(bg)
            setPadding((14 * dp).toInt(), (13 * dp).toInt(), (14 * dp).toInt(), (13 * dp).toInt())
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = (10 * dp).toInt() }
            setOnClickListener { onClick() }
        }

        card.addView(actionBtn(if (reminder.launchTarget.isEmpty()) "Start Block" else "Start & Open", R.drawable.btn_jewel) {
            dismissAlarmAndAct(tiny = false)
        })
        card.addView(actionBtn("Start 5 min", R.drawable.btn_glass) {
            dismissAlarmAndAct(tiny = true)
        })
        card.addView(actionBtn("Play Sound", R.drawable.btn_glass) {
            PadAudioPlayer.play(LucentCore.tuning.copy(seed = reminder.seed, timbre = reminder.timbre))
        })
        card.addView(actionBtn("Delay 15 min", R.drawable.btn_glass) {
            stopAlarmAndClearNotif()
            ExactAlarmScheduler.scheduleSnooze15m(this, reminder)
            Toast.makeText(this, "Delayed 15 minutes", Toast.LENGTH_SHORT).show()
            finish()
        })

        stage.addView(card)
        setContentView(stage)

        handler.post(padLoopRunnable)
    }

    private fun dismissAlarmAndAct(tiny: Boolean) {
        stopAlarmAndClearNotif()
        if (!reminder.isHabit && reminder.sourceId.isNotEmpty()) {
            LucentCore.startTask(reminder.sourceId, tiny)
        } else {
            LucentCore.startAdHoc(reminder.title, reminder.tinyAction, reminder.launchTarget, 0, reminder.durationMinutes, tiny)
        }
        ExactAlarmScheduler.updateSightlineNotification(this)

        // Dismiss lockscreen if locked so Auto-Launch opens right in front of the user
        val launchFn = {
            if (reminder.launchTarget.isNotEmpty()) {
                IntentLauncher.launch(this, reminder.launchTarget)
            }
            finish()
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val km = getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager
            if (km.isKeyguardLocked) {
                km.requestDismissKeyguard(this, object : KeyguardManager.KeyguardDismissCallback() {
                    override fun onDismissSucceeded() { launchFn() }
                    override fun onDismissCancelled() { finish() }
                    override fun onDismissError() { launchFn() }
                })
                return
            }
        }
        launchFn()
    }

    private fun stopAlarmAndClearNotif() {
        padLoopActive = false
        handler.removeCallbacks(padLoopRunnable)
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.cancel(ExactAlarmScheduler.NOTIF_ID_ALARM)
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        // Production undismissable reminder: choose Start, Start 5 min, or Delay 15 min.
    }

    override fun onDestroy() {
        stopAlarmAndClearNotif()
        super.onDestroy()
    }
}
