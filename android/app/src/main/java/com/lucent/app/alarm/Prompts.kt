package com.lucent.app.alarm

import android.app.KeyguardManager
import android.content.Context
import android.content.Intent
import android.media.AudioManager
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PadTuning
import com.lucent.app.ReminderData
import com.lucent.app.service.LucentGuardService
import com.lucent.app.ui.LucentDialog
import org.json.JSONObject

/**
 * What comes to the user on its own: time up, pause over, break over, what is next, time passing
 * without a block, what was missed or is due, and Plan Today when the day is first used. The core
 * says what (nOffer); this shows it as a card over the app in front, or as a notification when
 * Android does not let a card open. One thing asks at a time.
 */
object Prompts {
    private const val AGAIN_MS = 1_500L        // a card left with Home, or for another app, comes back at once
    private const val PLAN_AGAIN_MS = 300_000L // so does the plan, which is never a trap

    var card: JSONObject? = null
        private set
    @Volatile var cardVisible = false
    @Volatile var planVisible = false
    private var cardLeftAt = 0L
    private val main = Handler(Looper.getMainLooper())
    private var planLeftAt = 0L

    /** Ringing or talking: nothing covers a call. */
    fun inCall(ctx: Context): Boolean =
        (ctx.getSystemService(Context.AUDIO_SERVICE) as AudioManager).mode != AudioManager.MODE_NORMAL

    private fun inUse(ctx: Context): Boolean =
        (ctx.getSystemService(Context.POWER_SERVICE) as PowerManager).isInteractive &&
            !(ctx.getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager).isKeyguardLocked

    /** Android lets an app open over others while its accessibility service runs, or when it is in front. */
    fun canOpen(ctx: Context): Boolean = inUse(ctx) && !inCall(ctx) && (MainActivity.inFront || LucentGuardService.instance != null)

    /**
     * Asks the core what is due. [present]: somebody uses the phone, so what waits for them may show.
     * [hold]: something urgent is in front (a call, an alarm); time still counts.
     */
    fun offer(ctx: Context, present: Boolean, place: String = "", away: Boolean = false, hold: Boolean = false) {
        if (!LucentCore.dbInitialized) return
        val now = System.currentTimeMillis()
        val showing = card
        if (!hold && present && canOpen(ctx) && !(MainActivity.inFront && LucentDialog.open > 0)) Reminders.comeBack(ctx)
        // A dialog of Lucent is answered first
        val busy = hold || planVisible || Reminders.asking() || (MainActivity.inFront && LucentDialog.open > 0)
        val r = JSONObject(LucentCore.nOffer(JSONObject().put("present", present).put("away", away).put("place", place)
            .put("asking", busy).put("showing", showing?.optString("kind") ?: "").toString()))
        if (r.optBoolean("drop")) clear(ctx)
        r.optJSONObject("started")?.let { // it waited for the last block to be over
            if (!inCall(ctx) && !LucentCore.qaMode) PadAudioPlayer.play(PadTuning.from(it.optJSONObject("pad")))
            opened(ctx, it.optString("launch"))
            return
        }
        if (r.optBoolean("plan")) {
            // Without the app guard nothing covers Lucent itself: Today offers the plan, and there is setting up to do
            if (now - planLeftAt > PLAN_AGAIN_MS && (LucentGuardService.instance != null || !MainActivity.inFront)) showPlan(ctx)
            return
        }
        val c = r.optJSONObject("card")
        if (c != null) {
            card = c
            show(ctx, c, first = true)
        } else if (card != null && !cardVisible && !busy && present && canOpen(ctx) && now - cardLeftAt > AGAIN_MS) {
            card?.let { show(ctx, it, first = false) }
        }
    }

    private fun show(ctx: Context, c: JSONObject, first: Boolean) {
        cardLeftAt = System.currentTimeMillis()
        val app = ctx.applicationContext
        if (canOpen(ctx) && runCatching { app.startActivity(cardIntent(app)) }.isSuccess) {
            // Android can refuse without saying so; then the notification asks instead
            main.postDelayed({ if (card === c && !cardVisible) notify(app, c, first) }, 2000)
        } else {
            notify(app, c, first)
        }
    }

    private fun cardIntent(ctx: Context) = Intent(ctx, PromptActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_NO_ANIMATION)

    private fun notify(ctx: Context, c: JSONObject, chime: Boolean) {
        ExactAlarmScheduler.showPrompt(ctx, c, cardIntent(ctx))
        if (chime && !inCall(ctx) && !LucentCore.qaMode) PadAudioPlayer.play(LucentCore.tuning)
    }

    private fun showPlan(ctx: Context) {
        planLeftAt = System.currentTimeMillis()
        val open = Intent(ctx, PlanActivity::class.java).putExtra(PlanActivity.EXTRA_COVER, true)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
        if (canOpen(ctx)) runCatching { ctx.startActivity(open) } else ExactAlarmScheduler.showPlan(ctx, open)
    }

    /** The card went off screen. Unanswered, it waits in the notifications. */
    fun left(ctx: Context) {
        cardLeftAt = System.currentTimeMillis()
        card?.let { ExactAlarmScheduler.showPrompt(ctx.applicationContext, it, cardIntent(ctx.applicationContext)) }
    }

    fun planLeft() { planLeftAt = System.currentTimeMillis() }
    fun planAnswered(ctx: Context) {
        planLeftAt = 0
        LucentCore.loadSettings()
        ExactAlarmScheduler.cancelPrompt(ctx)
    }

    fun clear(ctx: Context) {
        card = null
        ExactAlarmScheduler.cancelPrompt(ctx)
        PromptActivity.open?.finish()
    }

    /** Runs a button of the card on screen. */
    fun act(ctx: Context, action: JSONObject) {
        clear(ctx)
        if (action.optString("act") == "none") return
        if (action.optString("act") == "reminder") {
            ReminderData.parse(action.optJSONObject("reminder")?.toString())?.let { r ->
                LucentCore.nAnswered(r.sourceId, r.isHabit) // the others missed wait for the end of this one
                if (LucentCore.startReminder(r, false)) opened(ctx, r.launchTarget)
                else main(ctx) { putExtra("action", "exit").putExtra("then_start", r.json) }
            }
            return
        }
        val r = JSONObject(LucentCore.nAct(action.toString()))
        when (r.optString("open")) {
            "plan" -> ctx.startActivity(Intent(ctx, PlanActivity::class.java).putExtra(PlanActivity.EXTRA_PICK, r.optString("pick"))
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP))
            "exit" -> main(ctx) { putExtra("action", "exit") }
            "block" -> main(ctx) { putExtra("action", "block").putExtra("shelf_item", r.optString("pick")) }
            else -> opened(ctx, r.optString("launch"))
        }
        Reminders.dispatch(ctx, ReminderData.list(r.optJSONArray("reminders")?.toString()))
        if (r.optString("open").isEmpty()) offer(ctx, present = true) // what waited for this answer
    }

    private fun main(ctx: Context, extra: Intent.() -> Unit) {
        ctx.startActivity(Intent(ctx, MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP).apply(extra))
    }

    private fun opened(ctx: Context, target: String) {
        if (target.isNotEmpty()) IntentLauncher.launch(ctx, target)
        ExactAlarmScheduler.syncAll(ctx)
    }
}
