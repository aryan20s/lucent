package com.lucent.app

import android.Manifest
import android.app.Activity
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.widget.FrameLayout
import android.widget.TextView
import com.lucent.app.alarm.ExactAlarmScheduler
import com.lucent.app.ui.GuardFragment
import com.lucent.app.ui.MorePagesFragment
import com.lucent.app.ui.Overlays
import com.lucent.app.ui.ShelvesFragment
import com.lucent.app.ui.StatsFragment
import com.lucent.app.ui.TodayFragment

class MainActivity : Activity() {
    private var activeTab = 0
    private lateinit var container: FrameLayout
    private lateinit var navs: List<TextView>
    private val handler = Handler(Looper.getMainLooper())
    private var activeTodayRef: TodayFragment? = null

    private val secTicker = object : Runnable {
        override fun run() {
            val softEnded = LucentCore.nativeTickSession(1)
            ExactAlarmScheduler.updateSightlineNotification(this@MainActivity)
            activeTodayRef?.refreshTimerOnly()
            if (softEnded) {
                Overlays.showSoftBlockEnd(this@MainActivity) { selectTab(0) }
            }
            handler.postDelayed(this, 1000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        LucentCore.ensureInit(this)
        setContentView(R.layout.activity_main)

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 101)
            }
        }

        // Arm exact sub-second AlarmClock wakeup + Ambient Sightline notification
        ExactAlarmScheduler.scheduleNext(this)
        ExactAlarmScheduler.updateSightlineNotification(this)

        container = findViewById(R.id.fragment_container)
        navs = listOf(
            findViewById(R.id.nav_today),
            findViewById(R.id.nav_shelves),
            findViewById(R.id.nav_guard),
            findViewById(R.id.nav_stats),
            findViewById(R.id.nav_more)
        )

        navs.forEachIndexed { idx, tv -> tv.setOnClickListener { selectTab(idx) } }
        findViewById<TextView>(R.id.top_park_btn).setOnClickListener {
            Overlays.showShutdownRitual(this) { selectTab(0) }
        }
        findViewById<TextView>(R.id.top_exit_btn).setOnClickListener {
            Overlays.showEmergencyExit(this) { selectTab(activeTab) }
        }

        selectTab(0)
    }

    override fun onResume() {
        super.onResume()
        LucentCore.reloadAll()
        ExactAlarmScheduler.scheduleNext(this)
        ExactAlarmScheduler.updateSightlineNotification(this)
        selectTab(activeTab)
        handler.removeCallbacks(secTicker)
        handler.postDelayed(secTicker, 1000L)
    }

    override fun onPause() {
        super.onPause()
        handler.removeCallbacks(secTicker)
    }

    private fun selectTab(idx: Int) {
        activeTab = idx
        container.removeAllViews()
        activeTodayRef = null
        val view = when (idx) {
            0 -> TodayFragment(this).also { activeTodayRef = it }.createView(container)
            1 -> ShelvesFragment(this).createView(container)
            2 -> GuardFragment(this).createView(container)
            3 -> StatsFragment(this).createView(container)
            else -> MorePagesFragment(this).createView(container)
        }
        container.addView(view)

        navs.forEachIndexed { i, tv ->
            tv.setTextColor(getColor(if (i == idx) R.color.text_primary else R.color.text_muted))
            tv.paint.isFakeBoldText = (i == idx)
        }
    }
}
