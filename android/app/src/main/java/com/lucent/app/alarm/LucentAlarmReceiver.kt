package com.lucent.app.alarm

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.ReminderData
import org.json.JSONObject

/**
 * Alarm wakeups (reminder due, block end, delayed habit) and the system events that move the
 * clock or restart the app, after which every alarm is armed again.
 */
class LucentAlarmReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val action = intent.action ?: return
        LucentCore.ensureInit(context)
        if (LucentCore.qaMode) return
        when (action) {
            Intent.ACTION_BOOT_COMPLETED,
            Intent.ACTION_TIME_CHANGED,
            Intent.ACTION_TIMEZONE_CHANGED,
            Intent.ACTION_MY_PACKAGE_REPLACED -> rearm(context)

            ExactAlarmScheduler.ACTION_FIRE_REMINDER, ExactAlarmScheduler.ACTION_BLOCK_END -> {
                // The core decides what is due (and claims it, so the open app never shows it twice)
                val due = JSONObject(LucentCore.nCollectDue())
                Reminders.dispatch(context, ReminderData.list(due.optJSONArray("reminders")?.toString()))
                val s = LucentCore.session()
                // With the app in front its own once-a-second tick shows Block Complete
                if (s.active && s.softEnded && !MainActivity.inFront) {
                    PadAudioPlayer.play(s.pad)
                    ExactAlarmScheduler.showBlockEnd(context, s.title)
                }
                rearm(context)
            }

            ExactAlarmScheduler.ACTION_HABIT_SNOOZE -> {
                ReminderData.parse(intent.getStringExtra(ReminderActivity.EXTRA_JSON))?.let {
                    Reminders.dispatch(context, listOf(it))
                }
            }
        }
    }

    private fun rearm(ctx: Context) {
        ExactAlarmScheduler.scheduleNext(ctx)
        ExactAlarmScheduler.scheduleBlockEnd(ctx)
        ExactAlarmScheduler.updateSightlineNotification(ctx)
    }
}
