package com.lucent.app.ui

import android.view.View
import android.widget.SeekBar
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PadTuning
import com.lucent.app.R
import java.util.Locale

/**
 * Reusable controller for the by-default-closed collapsible Tune ▾ dropdown
 * shared by both TodayFragment and CalendarFragment.
 */
class TunePanelController(
    root: View,
    private val toggleButton: TextView,
    private val getActiveConfig: () -> PadTuning,
    private val onRandomize: () -> Unit,
    private val onConfigChanged: () -> Unit
) {
    private val panel: View = root.findViewById(R.id.tune_panel_root)
    private val pitchSlider: DualRangeSliderView = root.findViewById(R.id.slider_pitch_range)
    private val valPitch: TextView = root.findViewById(R.id.val_pitch_range)
    private val seekSpeed: SeekBar = root.findViewById(R.id.seek_speed)
    private val valSpeed: TextView = root.findViewById(R.id.val_speed)
    private val seekNotes: SeekBar = root.findViewById(R.id.seek_notes)
    private val valNotes: TextView = root.findViewById(R.id.val_notes)
    private val seekAttack: SeekBar = root.findViewById(R.id.seek_attack)
    private val valAttack: TextView = root.findViewById(R.id.val_attack)
    private val seekTail: SeekBar = root.findViewById(R.id.seek_tail)
    private val valTail: TextView = root.findViewById(R.id.val_tail)
    private val seekWarmth: SeekBar = root.findViewById(R.id.seek_warmth)
    private val valWarmth: TextView = root.findViewById(R.id.val_warmth)

    init {
        toggleButton.setOnClickListener {
            val show = panel.visibility != View.VISIBLE
            panel.visibility = if (show) View.VISIBLE else View.GONE
            toggleButton.text = if (show) "Tune ▴" else "Tune ▾"
            if (show) syncFromConfig()
        }

        root.findViewById<View>(R.id.tune_randomize_btn).setOnClickListener {
            onRandomize()
        }

        root.findViewById<View>(R.id.tune_reset_btn).setOnClickListener {
            LucentCore.resetTuning()
            val c = getActiveConfig()
            c.minHz = LucentCore.tuning.minHz
            c.maxHz = LucentCore.tuning.maxHz
            c.stepSec = LucentCore.tuning.stepSec
            c.noteCount = LucentCore.tuning.noteCount
            c.attackSec = LucentCore.tuning.attackSec
            c.releaseSec = LucentCore.tuning.releaseSec
            c.warmthHz = LucentCore.tuning.warmthHz
            syncFromConfig()
            onConfigChanged()
            PadAudioPlayer.play(c)
        }

        pitchSlider.onChanged = { lo, hi ->
            applyShared { minHz = lo; maxHz = hi }
            valPitch.text = "${lo.toInt()}–${hi.toInt()} Hz"
            onConfigChanged()
        }
        pitchSlider.onReleased = { _, _ ->
            PadAudioPlayer.play(getActiveConfig())
        }

        bindSeek(seekSpeed,
            onProgress = { p ->
                val v = 0.14f + p * 0.01f
                applyShared { stepSec = v }
                valSpeed.text = String.format(Locale.US, "%.2f s", v)
                onConfigChanged()
            })
        bindSeek(seekNotes,
            onProgress = { p ->
                val n = 2 + p
                applyShared { noteCount = n }
                valNotes.text = n.toString()
                onConfigChanged()
            })
        bindSeek(seekAttack,
            onProgress = { p ->
                val v = 0.03f + p * 0.01f
                applyShared { attackSec = v }
                valAttack.text = String.format(Locale.US, "%.2f s", v)
                onConfigChanged()
            })
        bindSeek(seekTail,
            onProgress = { p ->
                val v = 0.6f + p * 0.1f
                applyShared { releaseSec = v }
                valTail.text = String.format(Locale.US, "%.1f s", v)
                onConfigChanged()
            })
        bindSeek(seekWarmth,
            onProgress = { p ->
                val hz = 300f + p * 50f
                applyShared { warmthHz = hz }
                valWarmth.text = "${hz.toInt()} Hz"
                onConfigChanged()
            })

        syncFromConfig()
    }

    private fun applyShared(block: PadTuning.() -> Unit) {
        LucentCore.tuning.apply(block)
        val c = getActiveConfig()
        if (c !== LucentCore.tuning) c.apply(block)
    }

    private fun bindSeek(bar: SeekBar, onProgress: (Int) -> Unit) {
        bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(sb: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser) onProgress(progress)
            }
            override fun onStartTrackingTouch(sb: SeekBar?) {}
            override fun onStopTrackingTouch(sb: SeekBar?) {
                PadAudioPlayer.play(getActiveConfig())
            }
        })
    }

    fun syncFromConfig() {
        val c = getActiveConfig()
        pitchSlider.setRange(c.minHz, c.maxHz)
        valPitch.text = "${c.minHz.toInt()}–${c.maxHz.toInt()} Hz"

        seekSpeed.progress = ((c.stepSec - 0.14f) / 0.01f).toInt().coerceIn(0, seekSpeed.max)
        valSpeed.text = String.format(Locale.US, "%.2f s", c.stepSec)

        seekNotes.progress = (c.noteCount - 2).coerceIn(0, seekNotes.max)
        valNotes.text = c.noteCount.toString()

        seekAttack.progress = ((c.attackSec - 0.03f) / 0.01f).toInt().coerceIn(0, seekAttack.max)
        valAttack.text = String.format(Locale.US, "%.2f s", c.attackSec)

        seekTail.progress = ((c.releaseSec - 0.6f) / 0.1f).toInt().coerceIn(0, seekTail.max)
        valTail.text = String.format(Locale.US, "%.1f s", c.releaseSec)

        seekWarmth.progress = ((c.warmthHz - 300f) / 50f).toInt().coerceIn(0, seekWarmth.max)
        valWarmth.text = "${c.warmthHz.toInt()} Hz"
    }
}
