package com.lucent.app.ui

import android.Manifest
import android.app.AlarmManager
import android.app.NotificationManager
import android.app.TimePickerDialog
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.PowerManager
import android.provider.Settings
import android.view.View
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.PadAudioPlayer
import com.lucent.app.R
import com.lucent.app.service.Ai
import com.lucent.app.service.LucentGuardService
import com.lucent.app.service.MediaTitles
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

        content.addView(Ui.switchRow(ctx, "Plan the day at first use", s.morningPlan) { save("morning_plan", it) })
        content.addView(hoursRow())
        content.addView(Ui.switchRow(ctx, "Ask what is next after 45 minutes without a block", s.timeChecks) { save("time_checks", it) })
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
            explainRestricted("App guard", "Installed apps, then Lucent") { ctx.startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) }
        })
        perms.addView(permRow("Video titles", "What is playing, such as the YouTube video. Notifications are not read", MediaTitles.isEnabled(ctx)) {
            explainRestricted("Video titles", "Lucent") { ctx.startActivity(Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS)) }
        })
        val power = ctx.getSystemService(PowerManager::class.java)
        perms.addView(permRow("Run in the background", "Keeps the phone from stopping Lucent to save battery", power?.isIgnoringBatteryOptimizations(ctx.packageName) == true) {
            ctx.startActivity(Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))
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

    /** Hours Plan Today picks times in: two buttons that open the clock. */
    private fun hoursRow(): View {
        val ctx = host
        val s = LucentCore.settings
        val pick = { key: String, now: Int, other: Int ->
            Ui.button(ctx, Ui.hhmm(now)) {
                TimePickerDialog(ctx, { _, h, m ->
                    if (h * 60 + m == other) host.toast("Use two different times.")
                    else {
                        LucentCore.saveSettings(JSONObject().put(key, h * 60 + m))
                        host.changed()
                    }
                }, now / 60, now % 60, true).show()
            }
        }
        return Ui.row(ctx, "Hours for planned tasks", if (s.taskTo < s.taskFrom) "Past midnight" else null,
            listOf(pick("task_from", s.taskFrom, s.taskTo).apply { contentDescription = "From ${Ui.hhmm(s.taskFrom)}" },
                pick("task_to", s.taskTo, s.taskFrom).apply { contentDescription = "To ${Ui.hhmm(s.taskTo)}" }))
    }

    /** Android 13 greys these switches out for apps that did not come from a store. */
    private fun explainRestricted(title: String, where: String, open: () -> Unit) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
            open()
            return
        }
        val dlg = LucentDialog(host, title)
        dlg.add(Ui.text(host, "Turn on Lucent in the list that opens ($where).", TextType.Body, R.color.text_secondary).apply { setPadding(0, 0, 0, host.px(10)) })
        dlg.add(Ui.text(host, "If the switch is greyed out: tap it once, open App Info here, choose ⋮ and “Allow restricted settings”, then try again.", TextType.Small, R.color.text_muted))
        dlg.leadingAction("App Info", Btn.Neutral) {
            host.startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:${host.packageName}")))
        }
        dlg.action("Continue", Btn.Primary) {
            dlg.dismiss()
            runCatching(open).onFailure { host.toast("Open Android Settings to allow this.") }
        }
        dlg.cancel()
        dlg.show()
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
