package com.lucent.app.alarm

import android.content.Context
import android.content.Intent
import android.net.Uri

/**
 * Opens what a block or shelf item points at: an installed package, an app URI (steam://) or a
 * web address. Returns false when nothing could open it; the caller says so.
 */
object IntentLauncher {
    fun launch(ctx: Context, rawTarget: String): Boolean {
        val target = rawTarget.trim()
        if (target.isEmpty()) return false

        // 1. Try installed package name if no scheme present
        if (!target.contains("://") && !target.contains(" ")) {
            val pkgIntent = ctx.packageManager.getLaunchIntentForPackage(target)
            if (pkgIntent != null) {
                pkgIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                return runCatching { ctx.startActivity(pkgIntent); true }.getOrDefault(false)
            }
        }

        // 2. Try URI / URL intent
        val uriStr = if (target.contains("://")) target else "https://$target"
        val viewIntent = Intent(Intent.ACTION_VIEW, Uri.parse(uriStr)).apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        return runCatching { ctx.startActivity(viewIntent); true }.getOrDefault(false)
    }
}
