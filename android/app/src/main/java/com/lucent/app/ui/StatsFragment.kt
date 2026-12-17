package com.lucent.app.ui

import android.content.Context
import android.content.Intent
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.R

class StatsFragment(private val ctx: Context) {
    fun createView(parent: ViewGroup): View {
        val view = LayoutInflater.from(ctx).inflate(R.layout.fragment_stats, parent, false)
        val hm = view.findViewById<HeatmapView>(R.id.stats_heatmap_view)
        val btnKb = view.findViewById<TextView>(R.id.stats_hm_kb)
        val btnMs = view.findViewById<TextView>(R.id.stats_hm_ms)

        val parts = LucentCore.nativeGetTelemetrySummary().split("|")
        if (parts.size >= 5) {
            val meters = parts[0].toDoubleOrNull() ?: 0.0
            val keys = parts[1].toLongOrNull() ?: 0L
            val shipped = parts[3].toIntOrNull() ?: 0
            val focusMin = (parts[4].toIntOrNull() ?: 0) / 60
            view.findViewById<TextView>(R.id.stat_mouse).text = String.format(java.util.Locale.US, "%.1f m", meters)
            view.findViewById<TextView>(R.id.stat_keys).text = keys.toString()
            view.findViewById<TextView>(R.id.stat_focus).text = "$focusMin min"
            view.findViewById<TextView>(R.id.stat_shipped).text = shipped.toString()
        }

        btnKb.setOnClickListener {
            hm.showMouse = false
            btnKb.setBackgroundResource(R.drawable.btn_jewel)
            btnMs.setBackgroundResource(R.drawable.btn_glass)
        }
        btnMs.setOnClickListener {
            hm.showMouse = true
            btnMs.setBackgroundResource(R.drawable.btn_jewel)
            btnKb.setBackgroundResource(R.drawable.btn_glass)
        }

        view.findViewById<View>(R.id.stats_export_btn).setOnClickListener {
            val md = LucentCore.nativeExportCoachMarkdown()
            android.app.AlertDialog.Builder(ctx)
                .setTitle("Coach Digest")
                .setMessage(md)
                .setPositiveButton("Close", null)
                .show()
        }
        return view
    }
}
