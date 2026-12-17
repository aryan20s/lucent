package com.lucent.app.ui

import android.view.View
import android.widget.SeekBar
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.PadAudioPlayer
import com.lucent.app.PadTuning
import com.lucent.app.R
import java.util.Locale
import kotlin.math.roundToInt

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
    /**
     * One stepped slider: its range, step, label and the PadTuning field it edits. The seek bar's
     * max, the progress -> value formula and its inverse all derive from this one definition.
     */
    private class TuneParam(
        val seekId: Int,
        val valueId: Int,
        val min: Float,
        val max: Float,
        val step: Float,
        val format: (Float) -> String,
        val get: (PadTuning) -> Float,
        val set: PadTuning.(Float) -> Unit
    ) {
        val steps: Int get() = ((max - min) / step).roundToInt()
        fun valueAt(progress: Int): Float = min + progress * step
        fun progressOf(value: Float): Int = ((value - min) / step).roundToInt().coerceIn(0, steps)
    }

    private class BoundParam(val param: TuneParam, val bar: SeekBar, val label: TextView)

    private val panel: View = root.findViewById(R.id.tune_panel_root)
    private val pitchSlider: DualRangeSliderView = root.findViewById(R.id.slider_pitch_range)
    private val valPitch: TextView = root.findViewById(R.id.val_pitch_range)
    private val params: List<BoundParam> = PARAMS.map {
        BoundParam(it, root.findViewById(it.seekId), root.findViewById(it.valueId))
    }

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
            c.copyTuningFrom(LucentCore.tuning)
            syncFromConfig()
            onConfigChanged()
            PadAudioPlayer.play(c)
        }

        pitchSlider.onChanged = { lo, hi ->
            applyShared { minHz = lo; maxHz = hi }
            valPitch.text = pitchLabel(lo, hi)
            onConfigChanged()
        }
        pitchSlider.onReleased = { _, _ ->
            PadAudioPlayer.play(getActiveConfig())
        }

        params.forEach { b ->
            b.bar.max = b.param.steps
            b.bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(sb: SeekBar?, progress: Int, fromUser: Boolean) {
                    if (!fromUser) return
                    val v = b.param.valueAt(progress)
                    applyShared { b.param.set(this, v) }
                    b.label.text = b.param.format(v)
                    onConfigChanged()
                }
                override fun onStartTrackingTouch(sb: SeekBar?) {}
                override fun onStopTrackingTouch(sb: SeekBar?) {
                    PadAudioPlayer.play(getActiveConfig())
                }
            })
        }

        syncFromConfig()
    }

    private fun applyShared(block: PadTuning.() -> Unit) {
        LucentCore.tuning.apply(block)
        val c = getActiveConfig()
        if (c !== LucentCore.tuning) c.apply(block)
    }

    fun syncFromConfig() {
        val c = getActiveConfig()
        pitchSlider.setRange(c.minHz, c.maxHz)
        valPitch.text = pitchLabel(c.minHz, c.maxHz)
        params.forEach { b ->
            val v = b.param.get(c)
            b.bar.progress = b.param.progressOf(v)
            b.label.text = b.param.format(v)
        }
    }

    private companion object {
        fun pitchLabel(lo: Float, hi: Float) = "${lo.toInt()}–${hi.toInt()} Hz"
        fun seconds(digits: Int): (Float) -> String = { v -> String.format(Locale.US, "%.${digits}f s", v) }

        // Same ranges as the desktop tune panel (PadConfig).
        val PARAMS = listOf(
            TuneParam(R.id.seek_speed, R.id.val_speed, 0.14f, 0.85f, 0.01f, seconds(2),
                { it.stepSec }, { stepSec = it }),
            TuneParam(R.id.seek_notes, R.id.val_notes, 2f, 7f, 1f, { it.roundToInt().toString() },
                { it.noteCount.toFloat() }, { noteCount = it.roundToInt() }),
            TuneParam(R.id.seek_attack, R.id.val_attack, 0.03f, 0.55f, 0.01f, seconds(2),
                { it.attackSec }, { attackSec = it }),
            TuneParam(R.id.seek_tail, R.id.val_tail, 0.6f, 3.5f, 0.1f, seconds(1),
                { it.releaseSec }, { releaseSec = it }),
            TuneParam(R.id.seek_warmth, R.id.val_warmth, 300f, 3200f, 50f, { "${it.toInt()} Hz" },
                { it.warmthHz }, { warmthHz = it })
        )
    }
}
