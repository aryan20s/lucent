package com.lucent.app.ui

import android.content.Context
import android.content.pm.PackageManager

/** Package name -> the app's own label ("com.discord" -> "Discord"), cached per process. */
object AppNames {
    private val cache = HashMap<String, String>()

    fun label(ctx: Context, pkg: String): String {
        if (pkg.isEmpty()) return pkg
        if (pkg == "browser") return "Browser"
        if (pkg == "AFK") return "Away"
        synchronized(cache) { cache[pkg]?.let { return it } }
        val name = try {
            val pm = ctx.packageManager
            @Suppress("DEPRECATION")
            pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString()
        } catch (_: PackageManager.NameNotFoundException) {
            pkg
        } catch (_: RuntimeException) {
            pkg
        }
        synchronized(cache) { cache[pkg] = name }
        return name
    }
}
