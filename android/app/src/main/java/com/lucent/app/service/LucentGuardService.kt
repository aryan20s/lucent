package com.lucent.app.service

import android.accessibilityservice.AccessibilityService
import android.app.KeyguardManager
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.PixelFormat
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityWindowInfo
import android.widget.FrameLayout
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.ReminderData
import com.lucent.app.alarm.Reminders
import com.lucent.app.ui.AppNames
import com.lucent.app.ui.Browsers
import com.lucent.app.ui.Btn
import com.lucent.app.ui.ButtonSize
import com.lucent.app.ui.MeterView
import com.lucent.app.ui.TextType
import com.lucent.app.ui.Ui
import com.lucent.app.ui.col
import com.lucent.app.ui.px
import org.json.JSONObject

/**
 * The Android guard, the counterpart of the desktop activity watcher and shield: it notes which
 * app (and, in a browser, which site) is in front, feeds the core every few seconds, and covers a
 * blocked app with the shield. Screen on/off and unlock drive the Away state and unlock habits.
 */
class LucentGuardService : AccessibilityService() {
    companion object {
        @Volatile var instance: LucentGuardService? = null
            private set

        private const val SAMPLE_MS = 5000L
        private const val IDLE_HABIT_SEC = 15 * 60

        fun isEnabled(ctx: Context): Boolean {
            val list = Settings.Secure.getString(ctx.contentResolver, Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES) ?: return false
            val me = ComponentName(ctx, LucentGuardService::class.java)
            return list.split(':').any { ComponentName.unflattenFromString(it) == me }
        }
    }

    private val handler = Handler(Looper.getMainLooper())
    private var pkg = ""
    private var url = ""
    private var lastUrlRead = 0L
    private var screenOn = true
    private var screenOffAt = 0L
    private var homePackages = emptySet<String>()

    private var shield: View? = null
    private var shieldKey = ""
    private var focusRequest: AudioFocusRequest? = null

    private val sampler = object : Runnable {
        override fun run() {
            sample()
            handler.postDelayed(this, SAMPLE_MS)
        }
    }
    private val sampleSoon = Runnable { sample() }

    private val screen = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            when (i.action) {
                Intent.ACTION_SCREEN_OFF -> {
                    screenOn = false
                    screenOffAt = System.currentTimeMillis() / 1000
                    handler.removeCallbacks(sampler)
                    // Away from here on: close the open interval and save it
                    LucentCore.nGuardSample(JSONObject().put("afk", true).toString())
                    LucentCore.nGuardFlush(false)
                }
                Intent.ACTION_SCREEN_ON -> {
                    screenOn = true
                    val km = getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager
                    if (!km.isKeyguardLocked) unlocked() // no lock screen: on is unlocked
                    handler.removeCallbacks(sampler)
                    handler.post(sampler)
                }
                Intent.ACTION_USER_PRESENT -> unlocked()
            }
        }
    }

    override fun onServiceConnected() {
        super.onServiceConnected()
        instance = this
        LucentCore.ensureInit(this)
        homePackages = queryHomePackages()
        val f = IntentFilter().apply {
            addAction(Intent.ACTION_SCREEN_OFF)
            addAction(Intent.ACTION_SCREEN_ON)
            addAction(Intent.ACTION_USER_PRESENT)
        }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(screen, f, Context.RECEIVER_NOT_EXPORTED) else registerReceiver(screen, f)
        handler.post(sampler)
    }

    override fun onDestroy() {
        instance = null
        handler.removeCallbacksAndMessages(null)
        runCatching { unregisterReceiver(screen) }
        clearShield()
        runCatching { LucentCore.nGuardFlush(true) }
        super.onDestroy()
    }

    override fun onInterrupt() {}

    override fun onAccessibilityEvent(e: AccessibilityEvent?) {
        e ?: return
        val p = e.packageName?.toString() ?: return
        if (runCatching { e.source?.window?.type == AccessibilityWindowInfo.TYPE_INPUT_METHOD }.getOrDefault(false)) return
        when (e.eventType) {
            AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED -> {
                // Our own shield is not an app the user switched to
                if (p == packageName && shield != null) return
                if (p != pkg) {
                    pkg = p
                    url = ""
                    lastUrlRead = 0
                }
                readUrl(force = true)
                handler.removeCallbacks(sampleSoon)
                handler.postDelayed(sampleSoon, 300)
            }
            AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED -> {
                if (p == pkg && Browsers.isBrowserPackage(p) && readUrl(force = false)) {
                    handler.removeCallbacks(sampleSoon)
                    handler.postDelayed(sampleSoon, 400)
                }
            }
        }
    }

    /** Reads the browser's address bar; true when the page changed. */
    private fun readUrl(force: Boolean): Boolean {
        val ids = Browsers.URL_BAR_IDS[pkg] ?: return false
        val now = System.currentTimeMillis()
        if (!force && now - lastUrlRead < 1000) return false
        lastUrlRead = now
        val root = rootInActiveWindow ?: return false
        var text = ""
        for (id in ids) {
            val node = runCatching { root.findAccessibilityNodeInfosByViewId(id) }.getOrNull()?.firstOrNull() ?: continue
            // An address bar being edited holds what the user types, not the page
            if (node.isFocused) return false
            text = node.text?.toString().orEmpty().trim()
            if (text.isNotEmpty()) break
        }
        if (text.isEmpty() || text.contains(' ') || !text.contains('.')) return false
        val full = if (text.contains("://")) text else "https://$text"
        if (full == url) return false
        url = full
        return true
    }

    private fun isSystem(p: String): Boolean =
        p == packageName || p == "com.android.systemui" || p in homePackages || p == "android"

    private fun sample() {
        if (!screenOn || pkg.isEmpty()) return
        val set = LucentCore.settings
        if (!set.tracking && !set.enforcement) {
            clearShield()
            return
        }
        val browser = Browsers.isBrowserPackage(pkg)
        val label = AppNames.label(this, pkg)
        val req = JSONObject()
            .put("app", pkg)
            .put("label", label)
            .put("title", label)
            .put("url", if (browser) url else "")
            .put("browser", browser)
            .put("system", isSystem(pkg))
            .put("ai", Ai.available(this))
        val res = runCatching { JSONObject(LucentCore.nGuardSample(req.toString())) }.getOrNull() ?: return
        res.optJSONObject("ai")?.let { ai -> Ai.tier3(this, ai) { sample() } }
        when (res.optString("action")) {
            "block" -> showShield(res, checkin = false, browser = browser, label = label)
            "checkin" -> showShield(res, checkin = true, browser = browser, label = label)
            else -> clearShield()
        }
    }

    /** Unlock: the System Unlock habit, and Idle 15 min after a long time with the screen off. */
    private fun unlocked() {
        val now = System.currentTimeMillis() / 1000
        val due = mutableListOf<ReminderData>()
        due += ReminderData.list(LucentCore.nFireAnchor(1, false))
        if (screenOffAt > 0 && now - screenOffAt >= IDLE_HABIT_SEC) due += ReminderData.list(LucentCore.nFireAnchor(2, false))
        screenOffAt = 0
        Reminders.dispatch(this, due)
    }

    private fun queryHomePackages(): Set<String> {
        val i = Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME)
        @Suppress("DEPRECATION")
        return runCatching { packageManager.queryIntentActivities(i, 0).map { it.activityInfo.packageName }.toSet() }.getOrDefault(emptySet())
    }

    // ---- Shield --------------------------------------------------------------------------------

    private fun showShield(res: JSONObject, checkin: Boolean, browser: Boolean, label: String) {
        val p = res.optJSONObject("prompt") ?: JSONObject()
        val key = "${res.optString("action")}|${res.optString("label")}|${res.optString("source")}|${p.optString("message")}"
        if (shield != null && key == shieldKey) return
        clearShield()
        shieldKey = key
        val ctx = this
        val root = FrameLayout(ctx).apply {
            setBackgroundColor(0xEB060C18.toInt())
            isClickable = true
            isFocusable = true
        }
        val card = Ui.card(ctx)
        card.addView(Ui.text(ctx, p.optString("title").ifEmpty { res.optString("label").ifEmpty { label } }, TextType.H1))
        val meta = p.optString("meta")
        if (meta.isNotEmpty()) card.addView(Ui.text(ctx, meta, TextType.Small, R.color.text_muted).apply { setPadding(0, px(4), 0, 0) })
        val msg = p.optString("message")
        if (msg.isNotEmpty()) card.addView(Ui.text(ctx, msg, TextType.Body, R.color.text_secondary).apply { setPadding(0, px(10), 0, 0) })
        val limit = p.optLong("limit")
        if (limit > 0) {
            val used = p.optLong("used")
            val over = used >= limit
            card.addView(MeterView(ctx, (used.toFloat() / limit).coerceIn(0f, 1f), col(if (over) R.color.accent_pink else R.color.accent_mint)),
                Ui.lp().apply { topMargin = px(14) })
        }

        val event = JSONObject()
            .put("app", if (browser) "browser" else pkg)
            .put("label", res.optString("label").ifEmpty { label })
            .put("domain", res.optString("domain"))
            .put("url", if (browser) url else "")
            .put("title", label)
            .put("context", res.optString("context"))
            .put("cache_target", res.optString("cache_target"))
            .put("task_id", res.optString("task_id"))
        val buttons = mutableListOf<View>()
        val btn = { text: String, style: Btn, f: () -> Unit -> buttons.add(Ui.button(ctx, text, style, ButtonSize.Large) { f() }) }
        if (checkin) {
            val sid = res.optString("service_id")
            val mark = res.optInt("mark")
            val name = res.optString("label").ifEmpty { label }
            btn(if (name.length <= 18) "Close $name" else "Close", Btn.Primary) {
                LucentCore.nCheckinAck(sid, mark)
                clearShield()
                performGlobalAction(GLOBAL_ACTION_HOME)
            }
            btn("Keep Using", Btn.Neutral) {
                LucentCore.nCheckinAck(sid, mark)
                clearShield()
            }
        } else {
            btn("Return to Focus", Btn.Primary) {
                clearShield()
                performGlobalAction(GLOBAL_ACTION_HOME)
                openLucent(null, null)
            }
            if (LucentCore.session().active || res.optString("source") == "quota") {
                btn("Appeal…", Btn.Neutral) { clearShield(); performGlobalAction(GLOBAL_ACTION_HOME); openLucent("appeal", event.toString()) }
            }
            btn("Emergency Exit…", Btn.Neutral) { clearShield(); performGlobalAction(GLOBAL_ACTION_HOME); openLucent("exit", null) }
        }
        buttons.forEachIndexed { i, b -> card.addView(b, Ui.lp().apply { topMargin = px(if (i == 0) 18 else 8) }) }
        root.addView(card, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER).apply {
            leftMargin = px(20); rightMargin = px(20)
        })

        val lp = WindowManager.LayoutParams(
            WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT,
            WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
            PixelFormat.TRANSLUCENT
        )
        val wm = getSystemService(Context.WINDOW_SERVICE) as WindowManager
        if (runCatching { wm.addView(root, lp) }.isSuccess) {
            shield = root
            pauseMedia()
        }
    }

    /** Removes the shield (appeal approved, utility access, guard turned off, app left). */
    fun clearShield() {
        val v = shield ?: return
        shield = null
        shieldKey = ""
        runCatching { (getSystemService(Context.WINDOW_SERVICE) as WindowManager).removeView(v) }
        resumeMedia()
    }

    private fun openLucent(action: String?, appeal: String?) {
        val i = Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
        if (action != null) i.putExtra("action", action)
        if (appeal != null) i.putExtra("appeal", appeal)
        runCatching { startActivity(i) }
    }

    // Android cannot mute one app; taking audio focus pauses what was playing behind the shield.
    private fun pauseMedia() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val am = getSystemService(Context.AUDIO_SERVICE) as AudioManager
        val req = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ASSISTANCE_SONIFICATION).build())
            .build()
        if (am.requestAudioFocus(req) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED) focusRequest = req
    }

    private fun resumeMedia() {
        val req = focusRequest ?: return
        focusRequest = null
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) (getSystemService(Context.AUDIO_SERVICE) as AudioManager).abandonAudioFocusRequest(req)
    }
}
