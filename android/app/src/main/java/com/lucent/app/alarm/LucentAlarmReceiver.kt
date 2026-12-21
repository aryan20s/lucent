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
            Intent.ACTION_MY_PACKAGE_REPLACED -> {
                catchUp(context, restarted = action == Intent.ACTION_BOOT_COMPLETED || action == Intent.ACTION_MY_PACKAGE_REPLACED)
                rearm(context)
            }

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
                ExactAlarmScheduler.habitSnoozeShown(context)
                ReminderData.parse(intent.getStringExtra(ReminderActivity.EXTRA_JSON))?.let {
                    Reminders.dispatch(context, listOf(it))
                }
            }
        }
    }

    /**
     * What came due while nothing was listening (the phone was off, or its clock moved): recent
     * misses ring now, older ones are reported as carryover, as when the app opens.
     */
    private fun catchUp(ctx: Context, restarted: Boolean) {
        val due = JSONObject(LucentCore.nCollectDue())
        Reminders.dispatch(ctx, ReminderData.list(due.optJSONArray("reminders")?.toString()))
        val carry = due.optInt("carryover")
        if (carry > 0) ExactAlarmScheduler.showCarryover(ctx, carry)
        if (!restarted) return
        ExactAlarmScheduler.restoreHabitSnooze(ctx)?.let { Reminders.dispatch(ctx, listOf(it)) }
        // A block that ran out while the phone was off still needs its Extend or Complete
        val s = LucentCore.session()
        if (s.active && s.softEnded && !MainActivity.inFront) ExactAlarmScheduler.showBlockEnd(ctx, s.title)
    }

    private fun rearm(ctx: Context) {
        ExactAlarmScheduler.scheduleNext(ctx)
        ExactAlarmScheduler.scheduleBlockEnd(ctx)
        ExactAlarmScheduler.updateSightlineNotification(ctx)
    }
}
