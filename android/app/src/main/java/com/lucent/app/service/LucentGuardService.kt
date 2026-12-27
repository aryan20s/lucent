package com.lucent.app.service

import android.accessibilityservice.AccessibilityService
import android.app.KeyguardManager
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.PixelFormat
import android.graphics.Point
import android.graphics.Rect
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.AlarmClock
import android.provider.Settings
import android.telecom.TelecomManager
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityWindowInfo
import android.widget.FrameLayout
import android.widget.ScrollView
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
    private var essential = emptySet<String>()
    private var essentialAt = 0L

    private var shield: View? = null
    private var shieldTop = 0
    private var shieldHeight = 0
    private var shieldScreen = 0 // the screen height the full shield was measured on
    private var shieldKey = ""
    private var focusRequest: AudioFocusRequest? = null

    private val sampler = object : Runnable {
        override fun run() {
            sample()
            handler.postDelayed(this, SAMPLE_MS)
        }
    }
    private val sampleSoon = Runnable { sample() }

    // Android holds USER_PRESENT back from apps in the background, so the unlock is watched for
    private val awaitUnlock = object : Runnable {
        override fun run() {
            if (!screenOn) return
            if ((getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager).isKeyguardLocked) {
                handler.postDelayed(this, 500)
                return
            }
            unlocked()
            handler.removeCallbacks(sampleSoon)
            handler.post(sampleSoon)
        }
    }

    private val screen = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            when (i.action) {
                Intent.ACTION_SCREEN_OFF -> {
                    screenOn = false
                    // A glance at the lock screen does not end the time away
                    if (screenOffAt == 0L) screenOffAt = System.currentTimeMillis() / 1000
                    handler.removeCallbacks(sampler)
                    handler.removeCallbacks(awaitUnlock)
                    clearShield() // the lock screen is never covered
                    // Away from here on: close the open interval and save it
                    LucentCore.nGuardSample(JSONObject().put("afk", true).toString())
                    LucentCore.nGuardFlush(false)
                }
                Intent.ACTION_SCREEN_ON -> {
                    screenOn = true
                    handler.removeCallbacks(awaitUnlock)
                    handler.post(awaitUnlock) // at once when there is no lock screen
                    handler.removeCallbacks(sampler)
                    handler.post(sampler)
                }
            }
        }
    }

    override fun onServiceConnected() {
        super.onServiceConnected()
        instance = this
        LucentCore.ensureInit(this)
        val f = IntentFilter().apply {
            addAction(Intent.ACTION_SCREEN_OFF)
            addAction(Intent.ACTION_SCREEN_ON)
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
        if (e.eventType == AccessibilityEvent.TYPE_WINDOWS_CHANGED) {
            // A banner, the shade or another window came or went
            placeShield()
            val front = appInFront()
            if (front != null && front != pkg) {
                handler.removeCallbacks(sampleSoon)
                handler.postDelayed(sampleSoon, 300)
            }
            return
        }
        val p = e.packageName?.toString() ?: return
        if (runCatching { e.source?.window?.type == AccessibilityWindowInfo.TYPE_INPUT_METHOD }.getOrDefault(false)) return
        when (e.eventType) {
            AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED -> {
                // Our own shield is not an app the user switched to; one of Lucent's screens is
                if (p == packageName && shield != null && e.className?.toString()?.startsWith(packageName) != true) return
                // System UI draws over apps without replacing them, so ask which app is still there
                if (p == "com.android.systemui" || p == "android") switchTo(appInFront() ?: return) else switchTo(p)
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

    private fun switchTo(p: String) {
        if (p == pkg) return
        pkg = p
        url = ""
        lastUrlRead = 0
    }

    /**
     * The app window filling the screen, as Android lists them; null when that cannot be told.
     * Android lists only what can be touched, so behind a dialog the dialog is the lone app window.
     */
    private fun appInFront(): String? {
        val screen = screenSize()
        val r = Rect()
        val apps = runCatching { windows }.getOrNull().orEmpty().filter { w ->
            w.type == AccessibilityWindowInfo.TYPE_APPLICATION &&
                !(Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && w.isInPictureInPictureMode)
        }
        val top = apps.filter { w ->
            w.getBoundsInScreen(r)
            r.width().toLong() * r.height() > screen.x.toLong() * screen.y / 2
        }.maxByOrNull { it.layer } ?: apps.singleOrNull() ?: return null
        return runCatching { top.root?.packageName?.toString() }.getOrNull()
    }

    private fun screenSize(): Point {
        val size = Point()
        @Suppress("DEPRECATION")
        (getSystemService(Context.WINDOW_SERVICE) as WindowManager).defaultDisplay.getRealSize(size)
        return size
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

    private fun isSystem(p: String): Boolean {
        val now = System.currentTimeMillis()
        if (now - essentialAt > 60_000) {
            essential = essentialApps()
            essentialAt = now
        }
        return p in essential
    }

    /**
     * Apps that are never blocked, whatever a limit or block says. Without them a rule that matches
     * too much could stop calls, emergency help and alarms, or keep the user from turning the guard
     * off or removing Lucent. The Wi-Fi sign-in page is how a phone "blocked until Gemini is
     * reachable" gets back online.
     */
    private fun essentialApps(): Set<String> {
        val out = hashSetOf(
            packageName, "android", "com.android.systemui", "com.android.settings",
            "com.android.phone", "com.android.server.telecom", "com.android.emergency",
            "com.google.android.apps.safetyhub", "com.sec.android.app.safetyassurance",
            "com.android.captiveportallogin", "com.google.android.captiveportallogin",
            "com.android.dialer", "com.google.android.dialer", "com.samsung.android.dialer",
            "com.android.incallui", "com.samsung.android.incallui",
            "com.android.cellbroadcastreceiver", "com.google.android.cellbroadcastreceiver",
            "com.android.permissioncontroller", "com.google.android.permissioncontroller",
            "com.android.packageinstaller", "com.google.android.packageinstaller",
            // Sign-in prompts, passkeys, the share sheet and file pickers other apps open
            "com.google.android.gms", "com.android.credentialmanager", "com.android.intentresolver",
            "com.android.documentsui", "com.google.android.documentsui"
        )
        val handlers = { i: Intent ->
            @Suppress("DEPRECATION")
            runCatching { packageManager.queryIntentActivities(i, 0).map { it.activityInfo.packageName } }.getOrDefault(emptyList())
        }
        out += handlers(Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME))
        out += handlers(Intent(Settings.ACTION_SETTINGS))
        out += handlers(Intent(AlarmClock.ACTION_SHOW_ALARMS))
        out += handlers(Intent(Intent.ACTION_DELETE, Uri.parse("package:$packageName")))
        runCatching { (getSystemService(Context.TELECOM_SERVICE) as TelecomManager).defaultDialerPackage }.getOrNull()?.let { out += it }
        return out
    }

    private fun sample() {
        if (!screenOn) return
        if ((getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager).isKeyguardLocked) {
            clearShield()
            return
        }
        appInFront()?.let { switchTo(it) }
        if (pkg.isEmpty()) return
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
        Reminders.dispatch(this, ReminderData.list(LucentCore.nTakeDue()))
        // A call that is ringing or in progress is never covered
        if ((getSystemService(Context.AUDIO_SERVICE) as AudioManager).mode != AudioManager.MODE_NORMAL) {
            clearShield()
            return
        }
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
            val step = p.optInt("step")
            val over = used >= limit
            val meterColor = col(when {
                checkin -> R.color.accent_amber
                over -> R.color.accent_pink
                else -> R.color.accent_mint
            })
            card.addView(MeterView(ctx, (used.toFloat() / limit).coerceIn(0f, 1f), meterColor,
                usedSec = used, limitSec = limit, stepSec = step),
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
                openLucent(null, null)
                clearShield()
            }
            if (LucentCore.session().active || res.optString("source") == "quota") {
                btn("Appeal…", Btn.Neutral) { openLucent("appeal", event.toString()); clearShield() }
            }
            btn("Emergency Exit…", Btn.Neutral) { openLucent("exit", null); clearShield() }
        }
        buttons.forEachIndexed { i, b -> card.addView(b, Ui.lp().apply { topMargin = px(if (i == 0) 18 else 8) }) }
        // On a short screen (landscape, large text, under a call banner) the card scrolls to its last button
        val holder = FrameLayout(ctx)
        holder.addView(card, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER).apply {
            leftMargin = px(20); rightMargin = px(20)
        })
        root.addView(ScrollView(ctx).apply { isFillViewport = true; addView(holder) })

        val lp = WindowManager.LayoutParams(
            WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT,
            WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            // Not touch-modal: taps outside its bounds (a banner above it) go to what is there
            WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
            PixelFormat.TRANSLUCENT
        )
        val wm = getSystemService(Context.WINDOW_SERVICE) as WindowManager
        if (runCatching { wm.addView(root, lp) }.isSuccess) {
            shield = root
            shieldHeight = 0
            pauseMedia()
            root.post { placeShield() }
        }
    }

    /** Pixels from the top of the screen that a banner, the shade or the power menu is using. */
    private fun systemCover(): Int {
        val screen = screenSize()
        val r = Rect()
        return runCatching { windows }.getOrNull().orEmpty().maxOfOrNull { w ->
            if (w.type != AccessibilityWindowInfo.TYPE_SYSTEM) return@maxOfOrNull 0
            w.getBoundsInScreen(r)
            if (r.top < screen.y / 20 && r.height() > screen.y / 8 && r.width() > screen.x / 2) r.bottom else 0
        } ?: 0
    }

    /**
     * The shield is drawn above everything, so it makes way for the system: below a banner (an
     * incoming call, a ringing alarm), and gone while the shade or power menu fills the screen.
     */
    private fun placeShield() {
        val v = shield ?: return
        val lp = v.layoutParams as? WindowManager.LayoutParams ?: return
        val screen = screenSize().y
        if ((shieldHeight == 0 || shieldScreen != screen) && lp.height == WindowManager.LayoutParams.MATCH_PARENT &&
            v.visibility == View.VISIBLE && v.height > 0) {
            val at = IntArray(2)
            v.getLocationOnScreen(at)
            shieldTop = at[1]
            shieldHeight = v.height
            shieldScreen = screen
        }
        val cover = systemCover()
        val inset = (cover - shieldTop).coerceAtLeast(0)
        val hide = cover > 0 && (shieldHeight == 0 || inset > shieldHeight / 2)
        val visibility = if (hide) View.GONE else View.VISIBLE
        val gravity = if (hide || inset == 0) Gravity.NO_GRAVITY else Gravity.TOP
        val y = if (hide) 0 else inset
        val height = if (hide || inset == 0) WindowManager.LayoutParams.MATCH_PARENT else shieldHeight - inset
        if (v.visibility == visibility && lp.gravity == gravity && lp.y == y && lp.height == height) return
        v.visibility = visibility
        lp.gravity = gravity
        lp.y = y
        lp.height = height
        runCatching { (getSystemService(Context.WINDOW_SERVICE) as WindowManager).updateViewLayout(v, lp) }
    }

    /** Removes the shield (appeal approved, utility access, guard turned off, app left). */
    fun clearShield() {
        val v = shield ?: return
        shield = null
        shieldKey = ""
        runCatching { (getSystemService(Context.WINDOW_SERVICE) as WindowManager).removeView(v) }
        resumeMedia()
    }

    // Lucent takes the blocked app's place. Going Home first would race the launch and end on the
    // home screen with nothing opened, so Home is only the fallback.
    private fun openLucent(action: String?, appeal: String?) {
        val i = Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
        if (action != null) i.putExtra("action", action)
        if (appeal != null) i.putExtra("appeal", appeal)
        runCatching { startActivity(i) }.onFailure { performGlobalAction(GLOBAL_ACTION_HOME) }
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
