package com.lucent.app.alarm

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import com.lucent.app.LucentCore
import com.lucent.app.ReminderData
import com.lucent.app.service.LucentGuardService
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
                collect(context)
                if (action == Intent.ACTION_BOOT_COMPLETED || action == Intent.ACTION_MY_PACKAGE_REPLACED) {
                    Reminders.dispatch(context, ExactAlarmScheduler.restoreHabitSnoozes(context))
                }
            }

            ExactAlarmScheduler.ACTION_FIRE_REMINDER, ExactAlarmScheduler.ACTION_BLOCK_END, ExactAlarmScheduler.ACTION_PROMPT -> collect(context)

            ExactAlarmScheduler.ACTION_HABIT_SNOOZE -> {
                ReminderData.parse(intent.getStringExtra(ReminderActivity.EXTRA_JSON))?.let {
                    ExactAlarmScheduler.habitSnoozeShown(context, it)
                    if (LucentCore.nHabitBack(it.sourceId, System.currentTimeMillis() / 1000L, it.durationMinutes, it.anchor)) Reminders.dispatch(context, listOf(it))
                }
            }
        }
        ExactAlarmScheduler.syncAll(context)
    }

    /**
     * What came due, also while nothing was listening (the phone was off, or its clock moved): recent
     * misses ring now, older ones share one card. The core claims each, so nothing shows twice.
     */
    private fun collect(ctx: Context) {
        val due = JSONObject(LucentCore.nCollectDue())
        Reminders.dispatch(ctx, ReminderData.list(due.optJSONArray("reminders")?.toString()))
        // Without the app guard nobody can tell when the phone is used, so what waits is told as a notification
        Prompts.offer(ctx, present = !LucentGuardService.isEnabled(ctx) || Prompts.canOpen(ctx))
    }
}
