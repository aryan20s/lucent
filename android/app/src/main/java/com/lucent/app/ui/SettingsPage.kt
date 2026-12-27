package com.lucent.app.ui

import android.Manifest
import android.app.AlarmManager
import android.app.NotificationManager
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.Settings
import android.view.View
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.R
import com.lucent.app.service.Ai
import com.lucent.app.service.LucentGuardService
import org.json.JSONObject

/** Settings: behaviour switches, what Android must allow, the default sound, AI review, local data. */
class SettingsPage(host: MainActivity) : Page(host) {
    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        content.addView(Ui.pageHeader(ctx, "Settings"))
        val s = LucentCore.settings
        val save = { key: String, v: Boolean ->
            LucentCore.saveSettings(JSONObject().put(key, v))
            host.syncSystem()
        }

        content.addView(Ui.switchRow(ctx, "Show sightline notification", s.sightline) { save("sightline", it) })
        content.addView(Ui.switchRow(ctx, "Show reminders full screen", s.fullscreen) { save("fullscreen", it) })
        content.addView(Ui.switchRow(ctx, "Track active apps and websites", s.tracking) { save("tracking", it) })
        content.addView(Ui.switchRow(ctx, "Enforce limits and focus blocking", s.enforcement) {
            if (!it && LucentCore.session().isLocked) {
                host.refresh() // the switch goes back on until the block is ended
                Dialogs.emergencyExit(host) {
                    save("enforcement", false)
                    host.refresh()
                }
            } else {
                save("enforcement", it)
                if (!it) LucentGuardService.instance?.clearShield()
            }
        })

        // What Android has to allow for the above to work; each row says what it is for
        val perms = Ui.card(ctx, "Permissions")
        val guardOn = LucentGuardService.isEnabled(ctx)
        perms.addView(permRow("App guard", "Tracks apps and sites and shows the block shield", guardOn) {
            ctx.startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))
        })
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val am = ctx.getSystemService(AlarmManager::class.java)
            perms.addView(permRow("Exact reminders", "Rings at the block’s start time", am?.canScheduleExactAlarms() == true) {
                ctx.startActivity(Intent(Settings.ACTION_REQUEST_SCHEDULE_EXACT_ALARM, Uri.parse("package:${ctx.packageName}")))
            })
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val granted = ctx.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) == PackageManager.PERMISSION_GRANTED
            perms.addView(permRow("Notifications", "Reminders, check-ins and the sightline", granted) { openAppNotifications() })
        }
        if (Build.VERSION.SDK_INT >= 34) {
            val nm = ctx.getSystemService(NotificationManager::class.java)
            perms.addView(permRow("Full-screen reminders", "Shows a reminder over the lock screen", nm?.canUseFullScreenIntent() == true) {
                ctx.startActivity(Intent(Settings.ACTION_MANAGE_APP_USE_FULL_SCREEN_INTENT, Uri.parse("package:${ctx.packageName}")))
            })
        }
        content.addView(perms)

        // Default sound for new blocks and habits
        val pad = LucentCore.tuning
        val soundSub = LucentCore.TIMBRES[pad.timbre.coerceIn(0, 3)] + " pad" + if (pad.tuned) ", tuned" else ""
        content.addView(Ui.row(ctx, "Default reminder sound", soundSub, listOf(
            Ui.button(ctx, "♪", Btn.Neutral, ButtonSize.Icon) { PadAudioPlayer.play(pad) }.apply { contentDescription = "Play default sound" },
            Ui.button(ctx, "Tune…") {
                Dialogs.tune(host, pad, "Default Reminder Sound") { LucentCore.saveDefaultPad() }
            }
        )))

        val hasKey = Ai.key(ctx).isNotBlank()
        content.addView(Ui.row(ctx, "AI review", if (hasKey) "Gemini key saved on this device" else "Off. Add a Gemini key to check unknown apps and sites.",
            listOf(Ui.button(ctx, if (hasKey) "Change Key…" else "Add Key…") { Dialogs.geminiKey(host) })))

        content.addView(Ui.row(ctx, "Local data", "Blocks, habits, shelves, limits, activity, and statistics",
            listOf(Ui.button(ctx, "Delete All Data…", Btn.Destructive) {
                Dialogs.afterBlock(host, LucentCore.session().isLocked) { Dialogs.deleteAll(host) }
            })))
        return scroll
    }

    private fun permRow(title: String, why: String, granted: Boolean, open: () -> Unit): View {
        val ctx = host
        val trailing = if (granted) Ui.text(ctx, "Allowed", TextType.Small, R.color.accent_mint).apply { setPadding(ctx.px(8), 0, ctx.px(8), 0) }
        else Ui.button(ctx, "Allow…") { runCatching(open).onFailure { host.toast("Open Android Settings to allow this.") } }
        return Ui.row(ctx, title, why, listOf(trailing))
    }

    private fun openAppNotifications() {
        host.startActivity(Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).putExtra(Settings.EXTRA_APP_PACKAGE, host.packageName))
    }
}
