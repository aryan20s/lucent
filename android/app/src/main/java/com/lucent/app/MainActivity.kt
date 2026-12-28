package com.lucent.app

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.PopupMenu
import android.widget.ScrollView
import android.widget.TextView
import com.lucent.app.alarm.ExactAlarmScheduler
import com.lucent.app.alarm.IntentLauncher
import com.lucent.app.alarm.PlanActivity
import com.lucent.app.alarm.Prompts
import com.lucent.app.alarm.Reminders
import com.lucent.app.ui.Btn
import com.lucent.app.ui.ButtonSize
import com.lucent.app.ui.Dialogs
import com.lucent.app.ui.LucentDialog
import com.lucent.app.ui.Page
import com.lucent.app.ui.QaSeed
import com.lucent.app.ui.SchedulePage
import com.lucent.app.ui.SettingsPage
import com.lucent.app.ui.ShelvesPage
import com.lucent.app.ui.StatsPage
import com.lucent.app.ui.TextType
import com.lucent.app.service.LucentGuardService
import com.lucent.app.ui.TodayPage
import com.lucent.app.ui.Ui
import com.lucent.app.ui.col
import com.lucent.app.ui.px
import org.json.JSONObject

class MainActivity : Activity() {
    companion object {
        const val TAB_TODAY = 0
        const val TAB_SCHEDULE = 1
        const val TAB_SHELVES = 2
        const val TAB_STATS = 3
        const val TAB_SETTINGS = 4
        private val TAB_NAMES = listOf("Today", "Schedule", "Shelves", "Statistics")

        /** True while the app is in front; the alarm receiver then leaves Block Complete to it. */
        @Volatile var inFront = false
            private set
    }

    private var tab = TAB_TODAY
    private lateinit var container: FrameLayout
    private lateinit var navs: List<TextView>
    private lateinit var toastHost: FrameLayout
    private val handler = Handler(Looper.getMainLooper())
    private var page: Page? = null
    private val scrollByTab = HashMap<Int, Int>()
    private var seconds = 0
    private var wasClosed = false
    private var lastCue = "\u0000"

    private val secTicker = object : Runnable {
        override fun run() {
            onSecond()
            handler.postDelayed(this, 1000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val debuggable = (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
        val qa = debuggable && intent.getBooleanExtra("qa", false)
        if (qa && LucentCore.dbInitialized && !LucentCore.qaMode) {
            // A broadcast opened the real database in this process first (Android 15+ sends
            // BOOT_COMPLETED to a force-stopped app on its next launch). A QA run never shares a
            // process with real data: start once more in a fresh process, or give up.
            finish()
            if (!intent.getBooleanExtra("qa_retry", false)) {
                startActivity(Intent(intent).putExtra("qa_retry", true).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            } else {
                android.util.Log.w("Lucent", "QA launch refused: the real database is already open in this process")
            }
            android.os.Process.killProcess(android.os.Process.myPid())
            return
        }
        LucentCore.ensureInit(this, qa)
        if (!LucentCore.dbInitialized) {
            AlertDialog.Builder(this).setTitle("Data could not be opened")
                .setMessage("Nothing would be saved, so Lucent cannot start. Free some storage, then try again.")
                .setPositiveButton("Try Again") { _, _ -> recreate() }
                .setNegativeButton("Close") { _, _ -> finish() }
                .setCancelable(false).show()
            return
        }
        if (qa && LucentCore.qaMode) QaSeed.seed()
        setContentView(buildShell())

        if (!LucentCore.qaMode && Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 101)
        }
        tab = intent.getIntExtra("tab", TAB_TODAY)
        selectTab(tab)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        if (intent.hasExtra("tab")) selectTab(intent.getIntExtra("tab", tab))
        handleIntentAction(intent)
    }

    override fun onResume() {
        super.onResume()
        if (!LucentCore.dbInitialized) return
        inFront = true
        LucentCore.loadSettings()
        // Catch up like the desktop at startup: recent misses fire, older ones share one card
        if (!LucentCore.qaMode) {
            val due = JSONObject(LucentCore.nCollectDue())
            Reminders.dispatch(this, ReminderData.list(due.optJSONArray("reminders")?.toString()))
        }
        syncSystem()
        refresh()
        handleIntentAction(intent)
        handler.removeCallbacks(secTicker)
        handler.post(secTicker)
    }

    override fun onPause() {
        super.onPause()
        inFront = false
        handler.removeCallbacks(secTicker)
    }

    private fun onSecond() {
        val r = JSONObject(LucentCore.nTick())
        val s = LucentCore.session()
        Reminders.dispatch(this, ReminderData.list(r.optJSONArray("reminders")?.toString()))
        page?.tick(s)
        if (LucentCore.settings.offDuty && ++seconds % 30 == 0) {
            LucentCore.loadSettings() // the daily reset ends it
            if (!LucentCore.settings.offDuty) changed()
        }
        if (wasClosed != LucentCore.settings.closed) {
            wasClosed = LucentCore.settings.closed
            changed()
        }
        // A dialog being filled in is not covered by a card, unless the block itself is over or paused
        if (!LucentCore.qaMode && (LucentDialog.open == 0 || s.active)) Prompts.offer(this, present = LucentDialog.open == 0)
        val cue = if (LucentCore.settings.sightline) LucentCore.nSightline() else ""
        if (cue != lastCue) {
            lastCue = cue
            ExactAlarmScheduler.updateSightlineNotification(this)
        }
    }

    /** Re-arms the next reminder, the block-end alarm and the sightline after any change. */
    fun syncSystem() {
        ExactAlarmScheduler.syncAll(this)
    }

    /** Rebuilds the current page from the database, keeping its scroll position. */
    fun refresh() {
        val p = page ?: return
        val old = container.getChildAt(0) as? ScrollView
        if (old != null) scrollByTab[tab] = old.scrollY
        container.removeAllViews()
        val v = p.build()
        container.addView(v)
        val y = scrollByTab[tab] ?: 0
        if (y > 0 && v is ScrollView) v.post { v.scrollTo(0, y) }
    }

    /** Called after anything that changes data: re-arm system state and redraw. */
    fun changed() {
        syncSystem()
        refresh()
    }

    fun selectTab(idx: Int) {
        val old = container.getChildAt(0) as? ScrollView
        if (old != null) scrollByTab[tab] = old.scrollY
        if (idx != tab) scrollByTab.remove(idx)
        tab = idx
        page = when (idx) {
            TAB_SCHEDULE -> SchedulePage(this)
            TAB_SHELVES -> ShelvesPage(this)
            TAB_STATS -> StatsPage(this)
            TAB_SETTINGS -> SettingsPage(this)
            else -> TodayPage(this)
        }
        navs.forEachIndexed { i, tv ->
            val on = i == idx
            tv.setTextColor(col(if (on) R.color.text_primary else R.color.text_muted))
            tv.typeface = if (on) android.graphics.Typeface.create("sans-serif-medium", android.graphics.Typeface.NORMAL)
            else android.graphics.Typeface.DEFAULT
            tv.background = if (on) Ui.round(this, 0x2E5CD4FF, 0, 12f) else null
        }
        container.removeAllViews()
        page?.let { container.addView(it.build()) }
    }

    private fun handleIntentAction(i: Intent?) {
        val action = i?.getStringExtra("action") ?: return
        i.removeExtra("action")
        when (action) {
            "exit" -> {
                val next = ReminderData.parse(i.getStringExtra("then_start"))
                val tiny = i.getBooleanExtra("then_tiny", false)
                Dialogs.emergencyExit(this, next?.let { r -> {
                    if (LucentCore.startReminder(r, tiny) && r.launchTarget.isNotEmpty()) IntentLauncher.launch(this, r.launchTarget)
                    changed()
                } })
            }
            "appeal" -> i.getStringExtra("appeal")?.let { Dialogs.appeal(this, JSONObject(it)) }
            "stop" -> if (LucentCore.session().active) Dialogs.pause(this, stop = true)
        }
    }

    fun openPlan(pick: String = "") = startActivity(Intent(this, PlanActivity::class.java).putExtra(PlanActivity.EXTRA_PICK, pick))

    // ---- Files (Storage Access Framework) -----------------------------------------------------------

    private val pendingPicks = HashMap<Int, (android.net.Uri?) -> Unit>()
    private var nextPick = 300

    /** Starts a document picker or creator; [done] gets the chosen file, or null when cancelled. */
    fun pickDocument(i: Intent, done: (android.net.Uri?) -> Unit) {
        val code = nextPick++
        pendingPicks[code] = done
        try {
            @Suppress("DEPRECATION")
            startActivityForResult(i, code)
        } catch (_: android.content.ActivityNotFoundException) {
            pendingPicks.remove(code)
            toast("No file picker is available on this device.")
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        pendingPicks.remove(requestCode)?.invoke(if (resultCode == RESULT_OK) data?.data else null)
    }

    // ---- Undo toast ----------------------------------------------------------------------------

    private val hideToast = Runnable { toastHost.removeAllViews() }

    /** A short status line above the navigation; with [undo] it offers Undo for 5.5 s. */
    fun toast(msg: String, undo: (() -> Unit)? = null) {
        toastHost.removeAllViews()
        handler.removeCallbacks(hideToast)
        val bar = Ui.hbox(this).apply {
            background = Ui.round(this@MainActivity, 0xF2101E34.toInt(), 0x57BAE0FF, 12f)
            setPadding(px(16), px(6), px(8), px(6))
            minimumHeight = px(48)
            elevation = px(6).toFloat()
        }
        bar.addView(Ui.text(this, msg, TextType.Body), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        if (undo != null) {
            bar.addView(Ui.button(this, "Undo", Btn.Flat) {
                toastHost.removeAllViews()
                undo()
            }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        toastHost.addView(bar, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM))
        handler.postDelayed(hideToast, if (undo != null) 5500L else 2600L)
    }

    /** After a delete: redraw, then offer Undo, which restores the item and redraws again. */
    fun deleted(msg: String) {
        changed()
        toast(msg) {
            if (LucentCore.nUndo()) changed()
        }
    }

    // ---- Shell ---------------------------------------------------------------------------------

    private fun buildShell(): View {
        val root = FrameLayout(this).apply { setBackgroundResource(R.drawable.bg_stage) }
        val column = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        val top = Ui.hbox(this).apply { setPadding(px(16), 0, px(4), 0) }
        top.addView(View(this).apply { background = Ui.gradient(this@MainActivity, 0xB854AEFF.toInt(), 0xC4226EE0.toInt(), 0x88B2E4FF.toInt(), 4f) },
            LinearLayout.LayoutParams(px(13), px(13)))
        top.addView(Ui.text(this, "Lucent", TextType.Title).apply { setPadding(px(10), 0, 0, 0) }, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        val more = Ui.button(this, "⋮", Btn.Flat, ButtonSize.Icon) {}
        more.setTextColor(col(R.color.text_primary))
        more.textSize = 20f
        more.contentDescription = "More actions"
        more.setOnClickListener { showOverflow(more) }
        top.addView(more, LinearLayout.LayoutParams(px(48), px(48)))
        column.addView(top, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, px(52)))
        column.addView(View(this).apply { setBackgroundColor(col(R.color.divider)) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, px(1)))

        container = FrameLayout(this)
        column.addView(container, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        column.addView(View(this).apply { setBackgroundColor(col(R.color.divider)) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, px(1)))

        val nav = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(col(R.color.nav_bg))
            setPadding(px(6), px(6), px(6), px(6))
        }
        navs = TAB_NAMES.mapIndexed { i, name ->
            TextView(this).apply {
                text = name
                textSize = 12.5f
                gravity = Gravity.CENTER
                maxLines = 1
                setOnClickListener { selectTab(i) }
                nav.addView(this, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
            }
        }
        column.addView(nav, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, px(58)))
        root.addView(column)

        toastHost = FrameLayout(this).apply { setPadding(px(12), 0, px(12), px(70)) }
        root.addView(toastHost, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM))
        return root
    }

    private fun showOverflow(anchor: View) {
        val menu = PopupMenu(this, anchor)
        menu.menu.add(0, 1, 0, "Park & Close…")
        menu.menu.add(0, 2, 1, "Emergency Exit…")
        menu.menu.add(0, 4, 2, "Pause Lucent…")
        menu.menu.add(0, 3, 3, "Settings")
        menu.setOnMenuItemClickListener {
            when (it.itemId) {
                1 -> Dialogs.afterBlock(this, LucentCore.session().isLocked) { Dialogs.parkAndClose(this) }
                2 -> Dialogs.emergencyExit(this)
                3 -> selectTab(TAB_SETTINGS)
                4 -> Dialogs.afterBlock(this, LucentCore.session().isStrict) { Dialogs.pauseLucent(this) }
            }
            true
        }
        menu.show()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (tab != TAB_TODAY) selectTab(TAB_TODAY) else @Suppress("DEPRECATION") super.onBackPressed()
    }
}
