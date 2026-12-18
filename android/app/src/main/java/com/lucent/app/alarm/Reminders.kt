package com.lucent.app.alarm

import android.content.Context
import android.content.Intent
import com.lucent.app.LucentCore
import com.lucent.app.ReminderData

/**
 * The reminder queue, as on the desktop: reminders show one at a time, and a block the user has
 * already started by the time its turn comes is skipped.
 */
object Reminders {
    private val queue = ArrayDeque<ReminderData>()
    @Volatile var showing = false

    fun dispatch(ctx: Context, list: List<ReminderData>) {
        if (list.isEmpty() || LucentCore.qaMode) return
        synchronized(queue) { list.forEach { r -> if (queue.none { it.id == r.id }) queue.addLast(r) } }
        if (!showing) next(ctx)
    }

    /** Shows the next queued reminder, if any. Called again when the reminder screen closes. */
    fun next(ctx: Context) {
        while (true) {
            val r = synchronized(queue) { queue.removeFirstOrNull() } ?: run { showing = false; return }
            if (!r.isHabit && r.sourceId.isNotEmpty()) {
                val s = LucentCore.session()
                if (s.active && s.taskId == r.sourceId) continue
            }
            showing = true
            ExactAlarmScheduler.showReminder(ctx.applicationContext, r)
            return
        }
    }

    fun intentFor(ctx: Context, r: ReminderData): Intent =
        Intent(ctx, ReminderActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            .putExtra(ReminderActivity.EXTRA_JSON, r.json)
}
