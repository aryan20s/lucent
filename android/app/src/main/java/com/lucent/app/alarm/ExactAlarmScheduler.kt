package com.lucent.app.alarm

import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.PowerManager
import android.provider.Settings
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.ReminderData

/**
 * Sub-second Android alarm scheduling using AlarmManager.setAlarmClock() (Doze-exempt hardware RTC wakeup),
 * plus silent persistent Ambient Sightline notification and battery-optimization helpers.
 */
object ExactAlarmScheduler {
    const val CHANNEL_ALARM = "lucent_exact_alarms"
    const val CHANNEL_SIGHTLINE = "lucent_ambient_sightline"
    const val ACTION_FIRE_REMINDER = "com.lucent.app.ACTION_FIRE_REMINDER"

    private const val REQ_NEXT_ALARM = 4001
    private const val REQ_TEST_ALARM = 4002
    private const val REQ_SHOW_MAIN = 4003
    const val NOTIF_ID_ALARM = 9001
    private const val NOTIF_ID_SIGHTLINE = 9002

    fun ensureChannels(ctx: Context) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager

        val alarmCh = NotificationChannel(
            CHANNEL_ALARM,
            "Lucent Undismissable Reminders",
            NotificationManager.IMPORTANCE_HIGH
        ).apply {
            description = "Exact full-screen task & habit reminders"
            lockscreenVisibility = Notification.VISIBILITY_PUBLIC
            setSound(null, null) // Warm pad synthesized natively via C++ PadSynth + AudioTrack
            enableVibration(true)
        }
        nm.createNotificationChannel(alarmCh)

        val sightCh = NotificationChannel(
            CHANNEL_SIGHTLINE,
            "Lucent Ambient Sightline",
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = "Single-line cue showing current block or next habit"
            setSound(null, null)
            enableVibration(false)
            setShowBadge(false)
        }
        nm.createNotificationChannel(sightCh)
    }

    /**
     * Reads the next upcoming scheduled task/habit from embedded SQLite and registers it
     * via AlarmManager.setAlarmClock() for sub-second Doze-exempt precision.
     */
    fun scheduleNext(ctx: Context): ReminderData? {
        LucentCore.ensureInit(ctx)
        ensureChannels(ctx)
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val next = LucentCore.nextAlarm()
        if (next == null) {
            val cancelPi = buildFirePendingIntent(ctx, REQ_NEXT_ALARM, null)
            am.cancel(cancelPi)
            return null
        }

        val triggerAtMs = next.fireEpochSec * 1000L
        scheduleExactAt(ctx, triggerAtMs, REQ_NEXT_ALARM, next)
        return next
    }

    /**
     * Testing Mode helper: fires a REAL Doze-exempt setAlarmClock() wakeup in `delaySec` seconds
     * so you can lock your phone and verify sub-second precision.
     */
    fun scheduleTestAlarmInSeconds(ctx: Context, delaySec: Int = 5) {
        LucentCore.ensureInit(ctx)
        ensureChannels(ctx)
        val active = LucentCore.tasks.firstOrNull { !it.completed } ?: LucentCore.activeTask()
        val ev = ReminderData(
            id = "test_alarm_${System.currentTimeMillis()}",
            sourceId = active.id,
            isHabit = false,
            title = active.title,
            tinyAction = active.tinyAction.ifEmpty { "Start for just 5 min" },
            launchTarget = active.launchTarget,
            strictness = active.strictness,
            bucket = active.bucket,
            durationMinutes = active.durationMinutes,
            seed = active.seed,
            timbre = active.timbre,
            reason = "Exact ${delaySec}s AlarmClock Test",
            fireEpochSec = (System.currentTimeMillis() / 1000L) + delaySec
        )
        scheduleExactAt(ctx, System.currentTimeMillis() + delaySec * 1000L, REQ_TEST_ALARM, ev)
    }

    fun scheduleSnooze15m(ctx: Context, ev: ReminderData) {
        ensureChannels(ctx)
        val triggerMs = System.currentTimeMillis() + 15L * 60L * 1000L
        val snoozed = ev.copy(reason = "Rescheduled +15m", fireEpochSec = triggerMs / 1000L)
        scheduleExactAt(ctx, triggerMs, REQ_TEST_ALARM, snoozed)
    }

    private fun scheduleExactAt(ctx: Context, triggerAtMs: Long, reqCode: Int, ev: ReminderData) {
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val showIntent = PendingIntent.getActivity(
            ctx,
            REQ_SHOW_MAIN,
            Intent(ctx, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        val firePi = buildFirePendingIntent(ctx, reqCode, ev)

        val canExact = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) am.canScheduleExactAlarms() else true
        if (canExact) {
            // Hardware RTC wakeup exempt from Doze Mode and App Standby Buckets!
            val info = AlarmManager.AlarmClockInfo(triggerAtMs, showIntent)
            am.setAlarmClock(info, firePi)
        } else {
            am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, triggerAtMs, firePi)
        }
    }

    private fun buildFirePendingIntent(ctx: Context, reqCode: Int, ev: ReminderData?): PendingIntent {
        val intent = Intent(ctx, LucentAlarmReceiver::class.java).apply {
            action = ACTION_FIRE_REMINDER
            if (ev != null) {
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
            }
        }
        return PendingIntent.getBroadcast(
            ctx,
            reqCode,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
    }

    /**
     * Silent persistent Ambient Sightline notification (1 line: current block or next habit).
     */
    fun updateSightlineNotification(ctx: Context) {
        LucentCore.ensureInit(ctx)
        ensureChannels(ctx)
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (!LucentCore.sightlineEnabled) {
            nm.cancel(NOTIF_ID_SIGHTLINE)
            return
        }

        val cue = LucentCore.buildSightlineCue()
        if (cue.isBlank()) {
            nm.cancel(NOTIF_ID_SIGHTLINE)
            return
        }
        val pi = PendingIntent.getActivity(
            ctx,
            REQ_SHOW_MAIN,
            Intent(ctx, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(ctx, CHANNEL_SIGHTLINE)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(ctx)
        }

        val notif = builder
            .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
            .setContentTitle(cue)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(pi)
            .build()

        runCatching { nm.notify(NOTIF_ID_SIGHTLINE, notif) }
    }

    fun isBatteryOptimizationIgnored(ctx: Context): Boolean {
        val pm = ctx.getSystemService(Context.POWER_SERVICE) as PowerManager
        return pm.isIgnoringBatteryOptimizations(ctx.packageName)
    }

    fun openBatteryOptimizationSettings(ctx: Context) {
        val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
            data = Uri.parse("package:${ctx.packageName}")
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        runCatching { ctx.startActivity(intent) }
    }

    fun canScheduleExact(ctx: Context): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return true
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        return am.canScheduleExactAlarms()
    }

    fun openExactAlarmSettings(ctx: Context) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val intent = Intent(Settings.ACTION_REQUEST_SCHEDULE_EXACT_ALARM).apply {
                data = Uri.parse("package:${ctx.packageName}")
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            }
            runCatching { ctx.startActivity(intent) }
        }
    }
}
