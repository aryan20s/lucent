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
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.ReminderData
import org.json.JSONObject

/**
 * Everything the system has to do on time: the next reminder (an alarm clock, exempt from Doze),
 * the end of the running block, a delayed habit, and the silent sightline notification.
 */
object ExactAlarmScheduler {
    const val CHANNEL_ALARM = "lucent_exact_alarms"
    const val CHANNEL_SIGHTLINE = "lucent_ambient_sightline"
    const val ACTION_FIRE_REMINDER = "com.lucent.app.ACTION_FIRE_REMINDER"
    const val ACTION_BLOCK_END = "com.lucent.app.ACTION_BLOCK_END"
    const val ACTION_HABIT_SNOOZE = "com.lucent.app.ACTION_HABIT_SNOOZE"
    const val ACTION_PROMPT = "com.lucent.app.ACTION_PROMPT"

    private const val REQ_NEXT_ALARM = 4001
    private const val REQ_HABIT_SNOOZE = 4002
    private const val REQ_SHOW_MAIN = 4003
    private const val REQ_BLOCK_END = 4004
    private const val REQ_REMINDER = 5101
    private const val REQ_PROMPT = 5102
    private const val REQ_WAKE = 4005
    const val NOTIF_ID_ALARM = 9001
    private const val NOTIF_ID_SIGHTLINE = 9002
    private const val NOTIF_ID_PROMPT = 9003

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

    private fun broadcast(ctx: Context, req: Int, action: String): PendingIntent {
        val i = Intent(ctx, LucentAlarmReceiver::class.java).setAction(action)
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
        if (next == null || LucentCore.settings.closed) { // while Lucent is paused the wake alarm brings it back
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

    /** Arms the next moment something may have to be asked: a pause or break over, the day's plan, what is due. */
    fun schedulePrompt(ctx: Context) {
        LucentCore.ensureInit(ctx)
        if (LucentCore.qaMode) return
        val am = ctx.getSystemService(Context.ALARM_SERVICE) as AlarmManager
        val pi = broadcast(ctx, REQ_WAKE, ACTION_PROMPT)
        val at = LucentCore.nNextWake() * 1000L
        if (at <= 0L) am.cancel(pi)
        else if (canExact(am)) am.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, at, pi)
        else am.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, at, pi)
    }

    /** Re-arms every alarm and the sightline after any change. */
    fun syncAll(ctx: Context) {
        if (LucentCore.qaMode) return
        LucentCore.loadSettings()
        Reminders.dropStarted(ctx)
        scheduleNext(ctx)
        scheduleBlockEnd(ctx)
        schedulePrompt(ctx)
        updateSightlineNotification(ctx)
    }

    /**
     * A habit has no schedule of its own to move, so Delay 15 min re-shows the same reminder. Each
     * habit has its own alarm and entry, so delaying one never replaces another.
     */
    fun scheduleHabitSnooze(ctx: Context, r: ReminderData) {
        val at = System.currentTimeMillis() + 15L * 60L * 1000L
        // Alarms do not survive a restart, so the delayed habit is written down as well
        snoozePrefs(ctx).edit().putString(snoozeKey(r), JSONObject().put("at", at).put("reminder", r.json).toString()).apply()
        armHabitSnooze(ctx, r, at)
    }

    fun habitSnoozeShown(ctx: Context, r: ReminderData) = snoozePrefs(ctx).edit().remove(snoozeKey(r)).apply()

    /** After a restart: arms the delayed habits again, and returns those whose time went by. */
    fun restoreHabitSnoozes(ctx: Context): List<ReminderData> {
        val now = System.currentTimeMillis()
        val due = mutableListOf<ReminderData>()
        for ((key, value) in snoozePrefs(ctx).all) {
            val o = runCatching { JSONObject(value as String) }.getOrNull()
            val r = ReminderData.parse(o?.optString("reminder"))
            if (o == null || r == null) {
                snoozePrefs(ctx).edit().remove(key).apply()
                continue
            }
            val at = o.optLong("at")
            if (at > now) {
                armHabitSnooze(ctx, r, at)
                continue
            }
            habitSnoozeShown(ctx, r)
            if (LucentCore.nHabitBack(r.sourceId, at / 1000L, r.durationMinutes, r.anchor)) due.add(r) // else it joins what was missed
        }
        return due
    }

    private fun snoozeKey(r: ReminderData) = r.sourceId.ifEmpty { r.id }

    private fun armHabitSnooze(ctx: Context, r: ReminderData, atMs: Long) {
        // Two pending intents are the same one unless their data differs; extras do not count
        val i = Intent(ctx, LucentAlarmReceiver::class.java).setAction(ACTION_HABIT_SNOOZE)
            .setData(Uri.fromParts("lucent-habit", snoozeKey(r), null)).putExtra(ReminderActivity.EXTRA_JSON, r.json)
        setAt(ctx, atMs, PendingIntent.getBroadcast(ctx, REQ_HABIT_SNOOZE, i, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE))
    }

    private fun snoozePrefs(ctx: Context) = ctx.getSharedPreferences("habit_snoozes", Context.MODE_PRIVATE)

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
            // Over a call it is only a notification
            val call = Prompts.inCall(ctx)
            if (LucentCore.settings.fullscreen && !call) b.setFullScreenIntent(pi, true)
            val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            runCatching { nm.notify(NOTIF_ID_ALARM, b.build()) }
            // Android may not let the screen open over another app, so the chime plays from here too
            if (call) return
            PadAudioPlayer.play(r.pad)
            // Opens directly when the app may start activities (app in front, or the screen is off)
            runCatching { ctx.startActivity(activity) }
        } finally {
            runCatching { if (wl.isHeld) wl.release() }
        }
    }

    /** The notification behind a card: it stays until the card is answered. */
    fun showPrompt(ctx: Context, c: JSONObject, open: Intent) {
        if (LucentCore.qaMode) return
        val text = listOf(c.optString("line"), c.optString("line2")).filter { it.isNotEmpty() }.joinToString("\n")
        notifyPrompt(ctx, c.optString("badge") + ": " + c.optString("title"), text, open)
    }

    fun showPlan(ctx: Context, open: Intent) {
        if (!LucentCore.qaMode) notifyPrompt(ctx, "Plan Today", "Choose up to three things for today.", open)
    }

    private fun notifyPrompt(ctx: Context, title: String, text: String, open: Intent) {
        ensureChannels(ctx)
        val pi = PendingIntent.getActivity(ctx, REQ_PROMPT, open, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        val n = builder(ctx, CHANNEL_ALARM)
            .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
            .setCategory(Notification.CATEGORY_REMINDER)
            .setContentTitle(title)
            .setContentText(text.lines().first())
            .setStyle(Notification.BigTextStyle().bigText(text))
            .setOnlyAlertOnce(true)
            .setAutoCancel(true)
            .setContentIntent(pi)
            .build()
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        runCatching { nm.notify(NOTIF_ID_PROMPT, n) }
    }

    fun cancelPrompt(ctx: Context) {
        (ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager).cancel(NOTIF_ID_PROMPT)
    }

    /** One silent line: the running block or what comes next. */
    fun updateSightlineNotification(ctx: Context) {
        LucentCore.ensureInit(ctx)
        val nm = ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val cue = if (LucentCore.qaMode || !LucentCore.settings.sightline || LucentCore.settings.closed) "" else LucentCore.nSightline()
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
