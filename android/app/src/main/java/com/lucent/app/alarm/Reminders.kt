package com.lucent.app.alarm

import android.app.NotificationManager
import android.content.Context
import android.content.Intent
import com.lucent.app.LucentCore
import com.lucent.app.ReminderData

/**
 * The reminders waiting to be answered. Only one is on screen; what came due last goes first, so a
 * reminder that is ignored or swiped away never holds back the ones after it. A block the user has
 * already started is skipped.
 */
object Reminders {
    private val waiting = ArrayDeque<ReminderData>()
    private var current: ReminderData? = null
    private var shownAt = 0L
    private var openedAt = 0L
    @Volatile var visible = false

    /** A reminder is on screen, or was a moment ago. One left alone for longer does not hold back the rest. */
    @Synchronized
    fun asking() = current != null && System.currentTimeMillis() - shownAt < 10 * 60_000L

    @Synchronized
    fun dispatch(ctx: Context, list: List<ReminderData>) {
        if (list.isEmpty() || LucentCore.qaMode) return
        val fresh = list.filter { r -> r.id != current?.id && waiting.none { it.id == r.id } }
        if (fresh.isEmpty()) return
        current?.let { waiting.addFirst(it) }
        current = null
        // The same block or habit due again replaces its older, unanswered reminder
        waiting.removeAll { old -> old.sourceId.isNotEmpty() && fresh.any { it.sourceId == old.sourceId } }
        fresh.asReversed().forEach { waiting.addFirst(it) }
        showNext(ctx)
    }

    /** The reminder screen for [r] was answered: show what waits behind it. */
    @Synchronized
    fun answered(ctx: Context, r: ReminderData) {
        LucentCore.nAnswered(r.sourceId, r.isHabit)
        val newer = current?.takeIf { it.id != r.id }
        if (newer != null) {
            // An older screen was answered; the newer reminder still needs its notification
            shownAt = System.currentTimeMillis()
            ExactAlarmScheduler.showReminder(ctx.applicationContext, newer)
            return
        }
        current = null
        showNext(ctx)
    }

    /** An unanswered reminder that was left for another app comes back in front of it. */
    @Synchronized
    fun comeBack(ctx: Context) {
        val r = current ?: return
        val now = System.currentTimeMillis()
        if (visible || started(r) || now - shownAt < 3000 || now - openedAt < 1500) return // it may still be opening
        openedAt = now
        runCatching { ctx.applicationContext.startActivity(intentFor(ctx, r)) }
    }

    /** Drops the reminder of a block that was started some other way. */
    @Synchronized
    fun dropStarted(ctx: Context) {
        val r = current ?: return
        if (!started(r)) return
        LucentCore.nAnswered(r.sourceId, r.isHabit)
        current = null
        (ctx.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager).cancel(ExactAlarmScheduler.NOTIF_ID_ALARM)
        showNext(ctx)
    }

    private fun started(r: ReminderData): Boolean {
        if (r.isHabit || r.sourceId.isEmpty()) return false
        val s = LucentCore.session()
        return s.active && s.taskId == r.sourceId
    }

    private fun showNext(ctx: Context) {
        while (true) {
            val r = waiting.removeFirstOrNull() ?: return
            if (started(r)) {
                LucentCore.nAnswered(r.sourceId, r.isHabit)
                continue
            }
            current = r
            shownAt = System.currentTimeMillis()
            ExactAlarmScheduler.showReminder(ctx.applicationContext, r)
            return
        }
    }

    fun intentFor(ctx: Context, r: ReminderData): Intent =
        Intent(ctx, ReminderActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            .putExtra(ReminderActivity.EXTRA_JSON, r.json)
}
