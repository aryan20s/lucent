package com.lucent.app.ui

import android.content.Context
import android.graphics.Typeface
import android.view.Gravity
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PadTuning
import com.lucent.app.R
import com.lucent.app.alarm.ExactAlarmScheduler

class CalendarFragment(private val ctx: Context) {
    private var selectedStrict = "Focused"
    private val composerPad = PadTuning(seed = "PAD-7E2C")

    fun createView(parent: ViewGroup): View {
        val raw = LayoutInflater.from(ctx).inflate(R.layout.fragment_calendar, parent, false) as ScrollView
        val view = raw.getChildAt(0) as LinearLayout
        raw.removeView(view)
        view.setPadding(0, 0, 0, 0)
        syncSharedDefaults()

        val motifView = view.findViewById<MotifDotsView>(R.id.cal_motif_view)
        val seedLabel = view.findViewById<TextView>(R.id.cal_seed_label)
        val titleInput = view.findViewById<EditText>(R.id.cal_input_title)
        val dodInput = view.findViewById<EditText>(R.id.cal_input_dod)
        val timeInput = view.findViewById<EditText>(R.id.cal_input_time)

        fun refreshMotif() {
            seedLabel.text = composerPad.seed
            motifView.setMotif(LucentCore.computeMotif(composerPad))
        }
        fun playComposer() {
            refreshMotif()
            motifView.animatePlayback(composerPad.stepSec)
            PadAudioPlayer.play(composerPad)
        }
        fun randomizeComposer() {
            composerPad.seed = LucentCore.nativeRandomSeed()
            playComposer()
        }

        val stBtns = listOf(
            "Gentle" to view.findViewById<TextView>(R.id.cal_st_1),
            "Focused" to view.findViewById<TextView>(R.id.cal_st_2),
            "Lockdown" to view.findViewById<TextView>(R.id.cal_st_3)
        )
        stBtns.forEach { (lvl, btn) ->
            btn.setOnClickListener {
                selectedStrict = lvl
                stBtns.forEach { (k, b) -> b.setBackgroundResource(if (k == lvl) R.drawable.btn_jewel else R.drawable.btn_glass) }
            }
        }

        val tmBtns = listOf(
            0 to view.findViewById<TextView>(R.id.cal_tm_warm),
            1 to view.findViewById<TextView>(R.id.cal_tm_glass),
            2 to view.findViewById<TextView>(R.id.cal_tm_velvet),
            3 to view.findViewById<TextView>(R.id.cal_tm_drift)
        )
        tmBtns.forEach { (idx, btn) ->
            btn.setOnClickListener {
                composerPad.timbre = idx
                tmBtns.forEach { (k, b) -> b.setBackgroundResource(if (k == idx) R.drawable.btn_jewel else R.drawable.btn_glass) }
                playComposer()
            }
        }

        view.findViewById<View>(R.id.cal_play_btn).setOnClickListener { playComposer() }
        view.findViewById<View>(R.id.cal_rand_btn).setOnClickListener { randomizeComposer() }

        TunePanelController(
            root = view,
            toggleButton = view.findViewById(R.id.cal_tune_toggle),
            getActiveConfig = { composerPad },
            onRandomize = ::randomizeComposer,
            onConfigChanged = ::refreshMotif
        )

        view.findViewById<View>(R.id.cal_save_btn).setOnClickListener {
            val title = titleInput.text.toString().trim()
            if (title.isEmpty()) {
                Toast.makeText(ctx, "Enter a title for this block.", Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            val tinyOrTarget = dodInput.text.toString().trim()
            val time = timeInput.text.toString().trim().ifEmpty { "19:00" }
            val hhmmValid = Regex("^([01]?\\d|2[0-3]):[0-5]\\d$").matches(time)
            if (!hhmmValid) {
                Toast.makeText(ctx, "Use 24-hour HH:MM format for start time (for example, 19:00).", Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            val launch = if (tinyOrTarget.contains("://") || tinyOrTarget.contains(".")) tinyOrTarget else ""
            val tiny = if (launch.isEmpty() && tinyOrTarget.isNotEmpty()) tinyOrTarget else "Start for 5 minutes"

            LucentCore.nativeUpsertTask(
                "", time, 30, title, tiny, launch,
                LucentCore.strictToInt(selectedStrict), 0, composerPad.seed, composerPad.timbre
            )
            LucentCore.reloadAll()
            ExactAlarmScheduler.scheduleNext(ctx)
            ExactAlarmScheduler.updateSightlineNotification(ctx)
            titleInput.setText("")
            dodInput.setText("")
            composerPad.seed = LucentCore.nativeRandomSeed()
            refreshMotif()
            rebuildBlocks(view)
        }

        refreshMotif()
        rebuildBlocks(view)
        return view
    }

    private fun syncSharedDefaults() {
        composerPad.minHz = LucentCore.tuning.minHz
        composerPad.maxHz = LucentCore.tuning.maxHz
        composerPad.stepSec = LucentCore.tuning.stepSec
        composerPad.noteCount = LucentCore.tuning.noteCount
        composerPad.attackSec = LucentCore.tuning.attackSec
        composerPad.releaseSec = LucentCore.tuning.releaseSec
        composerPad.warmthHz = LucentCore.tuning.warmthHz
    }

    private fun rebuildBlocks(root: View) {
        val container = root.findViewById<LinearLayout>(R.id.cal_blocks_container)
        container.removeAllViews()
        val dp = ctx.resources.displayMetrics.density

        if (LucentCore.tasks.isEmpty()) {
            container.addView(TextView(ctx).apply {
                text = "No scheduled blocks"
                textSize = 13f
                gravity = Gravity.CENTER
                setTextColor(ctx.getColor(R.color.text_primary))
                setPadding(0, (10 * dp).toInt(), 0, (4 * dp).toInt())
            })
            container.addView(TextView(ctx).apply {
                text = "Add a time block above with an optional first step and target link."
                textSize = 12f
                gravity = Gravity.CENTER
                setTextColor(ctx.getColor(R.color.text_muted))
                setPadding(0, 0, 0, (6 * dp).toInt())
            })
            return
        }

        LucentCore.tasks.forEach { t ->
            val card = LinearLayout(ctx).apply {
                orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL
                setBackgroundResource(R.drawable.bg_well)
                setPadding((10 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt(), (10 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = (8 * dp).toInt() }
            }
            card.addView(TextView(ctx).apply {
                text = t.startTime; textSize = 12f; setTextColor(ctx.getColor(R.color.text_muted))
                layoutParams = LinearLayout.LayoutParams((46 * dp).toInt(), LinearLayout.LayoutParams.WRAP_CONTENT)
            })
            val meta = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            }
            meta.addView(TextView(ctx).apply {
                text = t.title; textSize = 13f; paint.isFakeBoldText = t.active
                setTextColor(ctx.getColor(R.color.text_primary))
            })
            meta.addView(TextView(ctx).apply {
                text = "${t.bucket}   ${t.strictness}   ${t.durationMinutes} min"
                textSize = 11.5f; setTextColor(ctx.getColor(R.color.text_muted))
            })
            card.addView(meta)
            card.addView(TextView(ctx).apply {
                text = "♪"; textSize = 12f; setTextColor(ctx.getColor(R.color.text_primary)); setBackgroundResource(R.drawable.btn_glass)
                setPadding((9 * dp).toInt(), (5 * dp).toInt(), (9 * dp).toInt(), (5 * dp).toInt())
                setOnClickListener { PadAudioPlayer.play(LucentCore.tuning.copy(seed = t.seed, timbre = t.timbre)) }
            })
            card.addView(TextView(ctx).apply {
                text = "×"; textSize = 12f; setTextColor(ctx.getColor(R.color.accent_pink)); setBackgroundResource(R.drawable.btn_glass)
                setPadding((9 * dp).toInt(), (5 * dp).toInt(), (9 * dp).toInt(), (5 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (5 * dp).toInt() }
                setOnClickListener {
                    LucentCore.nativeDeleteTask(t.id)
                    LucentCore.reloadAll()
                    ExactAlarmScheduler.scheduleNext(ctx)
                    rebuildBlocks(root)
                }
            })
            container.addView(card)
        }
    }
}
