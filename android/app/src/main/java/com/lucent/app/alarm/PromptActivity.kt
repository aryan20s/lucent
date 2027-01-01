package com.lucent.app.alarm

import android.app.Activity
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.R
import com.lucent.app.ui.Btn
import com.lucent.app.ui.ButtonSize
import com.lucent.app.ui.TextType
import com.lucent.app.ui.Ui
import com.lucent.app.ui.col
import com.lucent.app.ui.px
import org.json.JSONObject

/** One card at the bottom of the screen, over whatever is open: the desktop's prompt card. */
class PromptActivity : Activity() {
    companion object {
        var open: PromptActivity? = null
            private set
    }

    private val handler = Handler(Looper.getMainLooper())
    private var repeatSec = 0
    private val chime = object : Runnable {
        override fun run() {
            if (!Prompts.inCall(this@PromptActivity) && !LucentCore.qaMode) PadAudioPlayer.play(LucentCore.tuning)
            if (repeatSec > 0) handler.postDelayed(this, repeatSec * 1000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        LucentCore.ensureInit(this)
        open = this
        show()
    }

    override fun onNewIntent(intent: android.content.Intent?) {
        super.onNewIntent(intent)
        show()
    }

    private fun show() {
        val c = Prompts.card
        if (c == null) { // from a notification of a process that is gone; what still matters is asked again
            finish()
            return
        }
        setContentView(build(c))
        window.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        window.setGravity(Gravity.BOTTOM)
        repeatSec = c.optInt("repeat")
        handler.removeCallbacks(chime)
        handler.post(chime)
    }

    private fun build(c: JSONObject): ViewGroup {
        val ctx = this
        val body = Ui.vbox(ctx).apply {
            background = Ui.gradient(ctx, 0xFA142742.toInt(), 0xFA0B1729.toInt(), 0x57BAE0FF, 16f)
            setPadding(px(18), px(16), px(18), px(16))
        }
        val head = Ui.hbox(ctx)
        head.addView(Ui.pill(ctx, c.optString("badge"), col(R.color.accent_cyan)))
        head.addView(Ui.line(ctx, c.optString("meta"), TextType.Small, R.color.text_secondary),
            Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = px(10) })
        if (c.optBoolean("undo")) head.addView(Ui.button(ctx, "Undo") {
            handler.removeCallbacks(chime)
            Prompts.act(applicationContext, JSONObject().put("act", "undo"))
            finish()
        }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        body.addView(head)
        body.addView(Ui.text(ctx, c.optString("title"), TextType.H1).apply { setPadding(0, px(10), 0, px(4)) })
        for (key in listOf("line", "line2")) {
            val s = c.optString(key)
            if (s.isNotEmpty()) body.addView(Ui.text(ctx, s, TextType.Body, R.color.text_secondary).apply { setPadding(0, px(2), 0, 0) })
        }
        val buttons = c.optJSONArray("buttons")
        for (i in 0 until (buttons?.length() ?: 0)) {
            val b = buttons!!.getJSONObject(i)
            body.addView(Ui.button(ctx, b.optString("label"), if (i == 0) Btn.Primary else Btn.Neutral, ButtonSize.Large) {
                handler.removeCallbacks(chime)
                Prompts.act(applicationContext, b.getJSONObject("do"))
                finish()
            }, Ui.lp().apply { topMargin = px(if (i == 0) 16 else 8) })
        }
        return ScrollView(ctx).apply { // short in landscape: the last button stays reachable
            val frame = LinearLayout(ctx).apply {
                setPadding(px(10), px(10), px(10), px(14))
                addView(body, Ui.lp())
            }
            addView(frame)
        }
    }

    override fun onResume() {
        super.onResume()
        Prompts.cardVisible = true
        ExactAlarmScheduler.cancelPrompt(this) // the card itself is here
    }

    override fun onPause() {
        super.onPause()
        Prompts.cardVisible = false
        if (!isFinishing) Prompts.left(this)
        handler.removeCallbacks(chime) // it does not ring on behind another app
    }

    override fun onDestroy() {
        if (open === this) open = null
        handler.removeCallbacksAndMessages(null)
        super.onDestroy()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        // Answered with one of its buttons; Home leaves it in the notifications
    }
}
