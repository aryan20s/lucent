package com.lucent.app.alarm

import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.PowerManager
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.ReminderData

/**
 * Everything the system has to do on time: the next reminder (an alarm clock, exempt from Doze),
 * the end of the running block, a delayed habit, and the silent sightline notification.
 */
object ExactAlarmScheduler {
    const val CHANNEL_ALARM = "lucent_exact_alarms"
    const val CHANNEL_SIGHTLINE = "lucent_ambient_sightline"
    const val CHANNEL_GUARD = "lucent_guard"
    const val ACTION_FIRE_REMINDER = "com.lucent.app.ACTION_FIRE_REMINDER"
    const val ACTION_BLOCK_END = "com.lucent.app.ACTION_BLOCK_END"
    const val ACTION_HABIT_SNOOZE = "com.lucent.app.ACTION_HABIT_SNOOZE"

    private const val REQ_NEXT_ALARM = 4001
    private const val REQ_HABIT_SNOOZE = 4002
    private const val REQ_SHOW_MAIN = 4003
    private const val REQ_BLOCK_END = 4004
    private const val REQ_REMINDER = 5101
    private const val REQ_SOFT_END = 5102
    const val NOTIF_ID_ALARM = 9001
    private const val NOTIF_ID_SIGHTLINE = 9002
    const val NOTIF_ID_BLOCK_END = 9003
    const val NOTIF_ID_GUARD = 9004

    private const val KEY_SNOOZE_JSON = "json"
    private const val KEY_SNOOZE_AT = "at"

    fun ensureChannels(ctx: Context) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.createNotificationChannel(NotificationChannel(CHANNEL_ALARM, "Reminders", NotificationManager.IMPORTANCE_HIGH).apply {
            description = "Block and habit reminders, and the end of a block"
            lockscreenVisibility = Notification.VISIBILITY_PUBLIC
            setSound(null, null) // the warm pad plays from the app
            enableVibration(true)
        })
        nm.createNotificationChannel(NotificationChannel(CHANNEL_SIGHTLINE, "Sightline", NotificationManager.IMPORTANCE_LOW).apply {
            description = "One line: the running block or what comes next"
            setSound(null, null)
            enableVibration(false)
            setShowBadge(false)
        })
        nm.createNotificationChannel(NotificationChannel(CHANNEL_GUARD, "Limits and check-ins", NotificationManager.IMPORTANCE_DEFAULT).apply {
            description = "Service limit check-ins and time-up notices"
            setSound(null, null)
            setShowBadge(false)
        })
    }

    private fun builder(ctx: Context, channel: String): Notification.Builder =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) Notification.Builder(ctx, channel)
        else @Suppress("DEPRECATION") Notification.Builder(ctx)

    private fun canExact(am: AlarmManager): Boolean =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.S || am.canScheduleExactAlarms()

    private fun mainIntent(ctx: Context, req: Int, action: String? = null): PendingIntent {
        val i = Intent(ctx, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
        if (action != null) i.putExtra("action", action)
        return PendingIntent.getActivity(ctx, req, i, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
    }

    private fun broadcast(ctx: Context, req: Int, action: String, extra: String? = null): PendingIntent {
        val i = Intent(ctx, LucentAlarmReceiver::class.java).setAction(action)
        if (extra != null) i.putExtra(ReminderActivity.EXTRA_JSON, extra)
        return PendingIntent.getBroadcast(ctx, req, i, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
    }

    private fun setAt(ctx: Context, atMs: Long, pi: PendingIntent) {
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        if (canExact(am)) am.setAlarmClock(AlarmManager.AlarmClockInfo(atMs, mainIntent(ctx, REQ_SHOW_MAIN)), pi)
        else am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, atMs, pi)
    }

    /** Arms the next scheduled reminder. The receiver asks the core what is due when it fires. */
    fun scheduleNext(ctx: Context): ReminderData? {
        LucentCore.ensureInit(ctx)
        if (LucentCore.qaMode) return null
        ensureChannels(ctx)
        val pi = broadcast(ctx, REQ_NEXT_ALARM, ACTION_FIRE_REMINDER)
        val next = LucentCore.nextAlarm()
        if (next == null) {
            (ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager).cancel(pi)
            return null
        }
        setAt(ctx, maxOf(System.currentTimeMillis() + 1000L, next.fireEpochSec * 1000L), pi)
        return next
    }

    /** Arms (or clears) the alarm for the moment the running block reaches zero. */
    fun scheduleBlockEnd(ctx: Context) {
        LucentCore.ensureInit(ctx)
        if (LucentCore.qaMode) return
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val pi = broadcast(ctx, REQ_BLOCK_END, ACTION_BLOCK_END)
        val s = LucentCore.session()
        if (!s.active || !s.running || s.softEnded || s.remainingSec <= 0) {
            am.cancel(pi)
            return
        }
        val at = System.currentTimeMillis() + s.remainingSec * 1000L
        if (canExact(am)) am.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, at, pi)
        else am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, at, pi)
    }

    /** A habit has no schedule of its own to move, so Delay 15 min re-shows the same reminder. */
    fun scheduleHabitSnooze(ctx: Context, r: ReminderData) {
        val at = System.currentTimeMillis() + 15L * 60L * 1000L
        // Alarms do not survive a restart, so the delayed habit is written down as well
        snoozePrefs(ctx).edit().putString(KEY_SNOOZE_JSON, r.json).putLong(KEY_SNOOZE_AT, at).apply()
        setAt(ctx, at, broadcast(ctx, REQ_HABIT_SNOOZE, ACTION_HABIT_SNOOZE, r.json))
    }

    fun habitSnoozeShown(ctx: Context) = snoozePrefs(ctx).edit().clear().apply()

    /** After a restart: arms the delayed habit again, or returns it when its time went by. */
    fun restoreHabitSnooze(ctx: Context): ReminderData? {
        val p = snoozePrefs(ctx)
        val r = ReminderData.parse(p.getString(KEY_SNOOZE_JSON, null)) ?: return null
        val at = p.getLong(KEY_SNOOZE_AT, 0L)
        val now = System.currentTimeMillis()
        if (at > now) {
            setAt(ctx, at, broadcast(ctx, REQ_HABIT_SNOOZE, ACTION_HABIT_SNOOZE, r.json))
            return null
        }
        habitSnoozeShown(ctx)
        return r.takeIf { now - at <= 60L * 60L * 1000L }
    }

    private fun snoozePrefs(ctx: Context) = ctx.getSharedPreferences("habit_snooze", Context.MODE_PRIVATE)

    /** Blocks whose start went by too long ago to ring, found while the app was closed. */
    fun showCarryover(ctx: Context, count: Int) {
        ensureChannels(ctx)
        val n = builder(ctx, CHANNEL_GUARD)
            .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
            .setContentTitle(if (count == 1) "1 earlier block moved to carryover" else "$count earlier blocks moved to carryover")
            .setAutoCancel(true)
            .setContentIntent(mainIntent(ctx, REQ_SHOW_MAIN))
            .build()
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        runCatching { nm.notify(NOTIF_ID_GUARD, n) }
    }

    /** Shows one reminder: a full-screen notification (over the lock screen) and the reminder screen. */
    fun showReminder(ctx: Context, r: ReminderData) {
        ensureChannels(ctx)
        val pm = ctx.getSystemService(Context.POWER_SERVICE) as PowerManager
        val wl = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "lucent:reminder_handoff")
        runCatching { wl.acquire(10_000L) }
        try {
            val activity = Reminders.intentFor(ctx, r)
            val pi = PendingIntent.getActivity(ctx, REQ_REMINDER, activity, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
            val b = builder(ctx, CHANNEL_ALARM)
                .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
                .setCategory(Notification.CATEGORY_ALARM)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .setContentTitle(r.title)
                .setContentText(r.tinyAction.ifEmpty { "Start for 5 minutes" })
                .setOngoing(true)
                .setAutoCancel(false)
                .setContentIntent(pi)
            if (LucentCore.settings.fullscreen) b.setFullScreenIntent(pi, true)
            val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            runCatching { nm.notify(NOTIF_ID_ALARM, b.build()) }
            // Android may not let the screen open over another app, so the chime plays from here too
            PadAudioPlayer.play(r.pad)
            // Opens directly when the app may start activities (app in front, or the screen is off)
            runCatching { ctx.startActivity(activity) }
        } finally {
            runCatching { if (wl.isHeld) wl.release() }
        }
    }

    /** The block reached zero while the app was closed: chime and offer Extend or Complete. */
    fun showBlockEnd(ctx: Context, title: String) {
        ensureChannels(ctx)
        val n = builder(ctx, CHANNEL_ALARM)
            .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
            .setCategory(Notification.CATEGORY_REMINDER)
            .setContentTitle("Block Complete")
            .setContentText(title.ifEmpty { "Focus Block" })
            .setAutoCancel(true)
            .setContentIntent(mainIntent(ctx, REQ_SOFT_END, "softend"))
            .build()
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        runCatching { nm.notify(NOTIF_ID_BLOCK_END, n) }
    }

    fun cancelBlockEnd(ctx: Context) {
        (ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager).cancel(NOTIF_ID_BLOCK_END)
    }

    /** One silent line: the running block or what comes next. */
    fun updateSightlineNotification(ctx: Context) {
        LucentCore.ensureInit(ctx)
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val cue = if (LucentCore.qaMode || !LucentCore.settings.sightline) "" else LucentCore.nSightline()
        if (cue.isBlank()) {
            nm.cancel(NOTIF_ID_SIGHTLINE)
            return
        }
        ensureChannels(ctx)
        val n = builder(ctx, CHANNEL_SIGHTLINE)
            .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
            .setContentTitle(cue)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .setContentIntent(mainIntent(ctx, REQ_SHOW_MAIN))
            .build()
        runCatching { nm.notify(NOTIF_ID_SIGHTLINE, n) }
    }
}
