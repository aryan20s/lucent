package com.lucent.app.alarm

import android.app.Activity
import android.app.KeyguardManager
import android.app.NotificationManager
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.LinearLayout
import android.widget.ScrollView
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.R
import com.lucent.app.ReminderData
import com.lucent.app.ui.Btn
import com.lucent.app.ui.ButtonSize
import com.lucent.app.ui.TextType
import com.lucent.app.ui.Ui
import com.lucent.app.ui.col
import com.lucent.app.ui.px

/**
 * The reminder screen: shows over the lock screen, repeats the block's warm pad until answered,
 * and offers Start (and open), Start 5 min, Play Sound and Delay 15 min, or After This Block and
 * Start Now while a strict block runs — the desktop reminder.
 */
class ReminderActivity : Activity() {
    companion object {
        const val EXTRA_JSON = "rem_json"
    }

    private val handler = Handler(Looper.getMainLooper())
    private var reminder: ReminderData? = null

    private val padLoop = object : Runnable {
        override fun run() {
            if (!Prompts.inCall(this@ReminderActivity)) reminder?.let { PadAudioPlayer.play(it.pad) }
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
            window.addFlags(WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED or WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON)
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        show(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        show(intent)
    }

    private fun show(i: Intent) {
        val r = ReminderData.parse(i.getStringExtra(EXTRA_JSON))
        if (r == null) {
            finish()
            return
        }
        reminder = r
        setContentView(build(r))
        handler.removeCallbacks(padLoop)
        handler.post(padLoop)
    }

    private fun build(r: ReminderData): ViewGroup {
        val ctx = this
        val stage = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setPadding(px(20), px(24), px(20), px(24))
        }
        val card = Ui.card(ctx)
        val head = Ui.hbox(ctx)
        head.addView(Ui.pill(ctx, LucentCore.strictLabel(r.strict), col(R.color.accent_cyan)))
        if (r.reason.isNotEmpty()) {
            head.addView(Ui.line(ctx, r.reason, TextType.Small, R.color.text_secondary),
                Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = px(10) })
        }
        card.addView(head)
        card.addView(Ui.text(ctx, r.title, TextType.H1).apply { setPadding(0, px(10), 0, px(12)) })
        val well = Ui.vbox(ctx).apply {
            background = Ui.wellBg(ctx)
            setPadding(px(14), px(12), px(14), px(12))
        }
        well.addView(Ui.text(ctx, "First 5 min: " + r.tinyAction.ifEmpty { "Start for 5 minutes" }, TextType.Body, R.color.text_secondary))
        if (r.launchTarget.isNotEmpty()) {
            well.addView(Ui.line(ctx, "Opens: ${r.launchTarget}", TextType.Small, R.color.accent_cyan).apply { setPadding(0, px(4), 0, 0) })
        }
        card.addView(well, Ui.lp().apply { bottomMargin = px(6) })

        val action = { label: String, style: Btn, f: () -> Unit ->
            card.addView(Ui.button(ctx, label, style, ButtonSize.Large) { f() }, Ui.lp().apply { topMargin = px(10) })
        }
        val busy = LucentCore.busy()?.takeIf { !it.over }
        if (busy != null) {
            card.addView(Ui.text(ctx, (if (r.isHabit) "Start Now pauses" else "Start Now ends") + " \u201C${busy.title}\u201D, which has ${busy.minutes} min left",
                TextType.Small, R.color.text_secondary), Ui.lp().apply { topMargin = px(6) })
            action("After This Block", Btn.Primary) { afterThis(r) }
            action("Start Now", Btn.Neutral) { begin(r) { LucentCore.startNow(r) } }
        } else {
            action(if (r.launchTarget.isEmpty()) "Start Block" else "Start & Open", Btn.Primary) { start(r, false) }
            action("Start 5 min", Btn.Neutral) { start(r, true) }
        }
        action("Play Sound", Btn.Neutral) { PadAudioPlayer.play(r.pad) }
        action("Delay 15 min", Btn.Neutral) { delay(r) }
        stage.addView(card, Ui.lp())
        // In landscape the card is taller than the screen; Delay must still be reachable
        return ScrollView(ctx).apply {
            isFillViewport = true
            setBackgroundResource(R.drawable.bg_stage)
            addView(stage)
        }
    }

    /** It starts by itself once the running block is over and answered. */
    private fun afterThis(r: ReminderData) {
        answer()
        LucentCore.nAfterThis(r.sourceId, r.isHabit)
        finishAndNext()
    }

    private fun start(r: ReminderData, tiny: Boolean) {
        val busy = LucentCore.busy()
        when {
            busy?.over == true -> afterThis(r) // the block that is over is asked about first
            busy != null && !r.isHabit -> setContentView(build(r)) // a strict block was started meanwhile: ask again
            else -> begin(r) { LucentCore.startReminder(r, tiny) }
        }
    }

    private fun begin(r: ReminderData, startIt: () -> Boolean) {
        answer()
        if (!startIt()) { // its block is gone
            finishAndNext()
            return
        }
        ExactAlarmScheduler.syncAll(this) // this block's start for today is used up
        val open = {
            if (r.launchTarget.isNotEmpty()) IntentLauncher.launch(this, r.launchTarget)
            finishAndNext()
        }
        val km = getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && km.isKeyguardLocked && r.launchTarget.isNotEmpty()) {
            km.requestDismissKeyguard(this, object : KeyguardManager.KeyguardDismissCallback() {
                override fun onDismissSucceeded() = open()
                override fun onDismissCancelled() = finishAndNext()
                override fun onDismissError() = open()
            })
            return
        }
        open()
    }

    /** Moves today's start 15 minutes later (the block) or shows the habit again in 15 minutes. */
    private fun delay(r: ReminderData) {
        answer()
        if (!r.isHabit && r.sourceId.isNotEmpty() && LucentCore.task(r.sourceId) != null) {
            LucentCore.nSnoozeTask(r.sourceId)
            ExactAlarmScheduler.scheduleNext(this)
            ExactAlarmScheduler.updateSightlineNotification(this)
        } else {
            ExactAlarmScheduler.scheduleHabitSnooze(this, r)
        }
        finishAndNext()
    }

    private fun answer() {
        handler.removeCallbacks(padLoop)
        (getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager).cancel(ExactAlarmScheduler.NOTIF_ID_ALARM)
    }

    private fun finishAndNext() {
        finish()
        reminder?.let { Reminders.answered(applicationContext, it) }
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        // A reminder is answered with one of its actions, as on the desktop
    }

    override fun onResume() {
        super.onResume()
        Reminders.visible = true
    }

    override fun onPause() {
        super.onPause()
        Reminders.visible = false
    }

    override fun onDestroy() {
        handler.removeCallbacks(padLoop)
        super.onDestroy()
    }
}
