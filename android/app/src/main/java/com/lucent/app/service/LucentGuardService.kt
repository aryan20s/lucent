package com.lucent.app.service

import android.accessibilityservice.AccessibilityService
import android.view.accessibility.AccessibilityEvent

/**
 * Dormant stub during non-functional UI Demo mode (not registered in AndroidManifest.xml).
 */
class LucentGuardService : AccessibilityService() {
    override fun onAccessibilityEvent(event: AccessibilityEvent?) {}
    override fun onInterrupt() {}
}
