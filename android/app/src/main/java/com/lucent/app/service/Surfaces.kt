package com.lucent.app.service

import android.graphics.Rect
import android.view.accessibility.AccessibilityNodeInfo

/**
 * Short-form video inside an app that is not only that: YouTube Shorts and Instagram Reels. The
 * player is known by the ids of its views and judged as the page it is on the web, so the same
 * rules, limits and statistics apply. An app update may rename them; then it is only the app again.
 */
object Surfaces {
    private class Surface(val url: String, vararg val ids: String)

    private val KNOWN = mapOf(
        "com.google.android.youtube" to Surface("https://www.youtube.com/shorts",
            "reel_recycler", "reel_watch_fragment_root", "reel_watch_player", "reel_player_page_container"),
        "com.instagram.android" to Surface("https://www.instagram.com/reels", "clips_viewer_view_pager", "clips_viewer_container")
    )

    fun has(pkg: String) = KNOWN.containsKey(pkg)

    /** The address of what fills the screen in [pkg], or "". */
    fun url(pkg: String, root: AccessibilityNodeInfo?, screenHeight: Int): String {
        val s = KNOWN[pkg] ?: return ""
        root ?: return ""
        val r = Rect()
        for (id in s.ids) {
            val nodes = runCatching { root.findAccessibilityNodeInfosByViewId("$pkg:id/$id") }.getOrNull() ?: continue
            for (n in nodes) {
                n.getBoundsInScreen(r)
                if (n.isVisibleToUser && r.height() > screenHeight / 2) return s.url
            }
        }
        return ""
    }
}
