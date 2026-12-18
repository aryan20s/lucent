package com.lucent.app.alarm

import android.app.Notification
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.PowerManager
import com.lucent.app.LucentCore

/**
 * Receives exact AlarmClock wakeups, BOOT_COMPLETED / TIME_SET re-schedules,
 * and USER_PRESENT (morning unlock) event-anchored habit triggers.
 * Acquires a brief 10s partial WakeLock so older phones never slip back to sleep before
 * the full-screen undismissable ReminderActivity launches.
 */
class LucentAlarmReceiver : BroadcastReceiver() {

    override fun onReceive(context: Context, intent: Intent) {
        val action = intent.action ?: return
        LucentCore.ensureInit(context)

        when (action) {
            Intent.ACTION_BOOT_COMPLETED,
            Intent.ACTION_TIME_CHANGED,
            Intent.ACTION_TIMEZONE_CHANGED,
            Intent.ACTION_MY_PACKAGE_REPLACED -> {
                ExactAlarmScheduler.scheduleNext(context)
                ExactAlarmScheduler.updateSightlineNotification(context)
            }

            Intent.ACTION_USER_PRESENT -> {
                // Event-Anchored Habit Trigger: Morning / phone unlock
                val ev = LucentCore.fireAnchor(triggerType = 5, ignoreCooldown = false)
                if (ev != null) {
                    launchFullScreenReminder(context, Intent().apply {
                        putExtra("rem_id", ev.id)
                        putExtra("rem_source_id", ev.sourceId)
                        putExtra("rem_is_habit", ev.isHabit)
                        putExtra("rem_title", ev.title)
                        putExtra("rem_tiny", ev.tinyAction)
                        putExtra("rem_launch", ev.launchTarget)
                        putExtra("rem_strict", ev.strictness)
                        putExtra("rem_bucket", ev.bucket)
                        putExtra("rem_dur", ev.durationMinutes)
                        putExtra("rem_seed", ev.seed)
                        putExtra("rem_timbre", ev.timbre)
                        putExtra("rem_reason", ev.reason)
                    })
                }
            }

            ExactAlarmScheduler.ACTION_FIRE_REMINDER -> {
                if (!isForBlockInProgress(intent)) launchFullScreenReminder(context, intent)
                // Immediately arm the next scheduled alarm so chain never breaks
                ExactAlarmScheduler.scheduleNext(context)
            }
        }
    }

    /** A block the user already started early (or after a delay) reaches its start time silently. */
    private fun isForBlockInProgress(intent: Intent): Boolean {
        if (intent.getBooleanExtra("rem_is_habit", false)) return false
        if (intent.getStringExtra("rem_id").orEmpty().startsWith("test_alarm_")) return false
        val sourceId = intent.getStringExtra("rem_source_id").orEmpty()
        val s = LucentCore.sessionState()
        return sourceId.isNotEmpty() && s.active && s.taskId == sourceId
    }

    private fun launchFullScreenReminder(context: Context, src: Intent) {
        val pm = context.getSystemService(Context.POWER_SERVICE) as PowerManager
        val wl = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "lucent:exact_alarm_handoff")
        runCatching { wl.acquire(10_000L) }

        try {
            ExactAlarmScheduler.ensureChannels(context)

            val activityIntent = Intent(context, ReminderActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                putExtras(src)
            }

            val fullScreenPi = PendingIntent.getActivity(
                context,
                5101,
                activityIntent,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            )

            val title = src.getStringExtra("rem_title") ?: "Lucent Reminder"
            val tiny = src.getStringExtra("rem_tiny") ?: "Start for just 5 min"
            val strict = src.getStringExtra("rem_strict") ?: "Focused"

            val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                Notification.Builder(context, ExactAlarmScheduler.CHANNEL_ALARM)
            } else {
                @Suppress("DEPRECATION")
                Notification.Builder(context)
            }

            val notif = builder
                .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
                .setCategory(Notification.CATEGORY_ALARM)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .setContentTitle("$strict · $title")
                .setContentText(tiny)
                .setOngoing(true)
                .setAutoCancel(false)
                .setFullScreenIntent(fullScreenPi, true)
                .setContentIntent(fullScreenPi)
                .build()

            val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            runCatching { nm.notify(ExactAlarmScheduler.NOTIF_ID_ALARM, notif) }

            // Also directly launch the activity if screen is unlocked / foreground allowed
            runCatching { context.startActivity(activityIntent) }
        } finally {
            runCatching { if (wl.isHeld) wl.release() }
        }
    }
}
