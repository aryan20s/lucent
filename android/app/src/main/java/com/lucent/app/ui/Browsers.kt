package com.lucent.app.ui

/** Browser identities on Android, and the URL bar each one exposes to accessibility. */
object Browsers {
    /** Package -> view id of its address bar (read to learn the page a block is about). */
    val URL_BAR_IDS: Map<String, List<String>> = mapOf(
        "com.android.chrome" to listOf("com.android.chrome:id/url_bar"),
        "com.chrome.beta" to listOf("com.chrome.beta:id/url_bar"),
        "com.chrome.dev" to listOf("com.chrome.dev:id/url_bar"),
        "com.brave.browser" to listOf("com.brave.browser:id/url_bar"),
        "com.microsoft.emmx" to listOf("com.microsoft.emmx:id/url_bar"),
        "com.vivaldi.browser" to listOf("com.vivaldi.browser:id/url_bar"),
        "com.opera.browser" to listOf("com.opera.browser:id/url_field"),
        "com.sec.android.app.sbrowser" to listOf("com.sec.android.app.sbrowser:id/location_bar_edit_text"),
        "org.mozilla.firefox" to listOf("org.mozilla.firefox:id/mozac_browser_toolbar_url_view"),
        "org.mozilla.firefox_beta" to listOf("org.mozilla.firefox_beta:id/mozac_browser_toolbar_url_view"),
        "org.mozilla.focus" to listOf("org.mozilla.focus:id/display_url"),
        "com.duckduckgo.mobile.android" to listOf("com.duckduckgo.mobile.android:id/omnibarTextInput"),
        "com.kiwibrowser.browser" to listOf("com.kiwibrowser.browser:id/url_bar")
    )

    fun isBrowserPackage(pkg: String): Boolean = URL_BAR_IDS.containsKey(pkg.lowercase())

    /** The desktop's browser executables, so a list written on Windows is checked the same way. */
    fun isBrowserExe(exe: String): Boolean = exe.lowercase() in setOf(
        "chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe", "vivaldi.exe", "arc.exe",
        "zen.exe", "waterfox.exe", "librewolf.exe", "chromium.exe"
    )
}
