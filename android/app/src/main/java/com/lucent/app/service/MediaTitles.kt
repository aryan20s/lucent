package com.lucent.app.service

import android.content.ComponentName
import android.content.Context
import android.media.MediaMetadata
import android.media.session.MediaController
import android.media.session.MediaSessionManager
import android.media.session.PlaybackState
import android.provider.Settings
import android.service.notification.NotificationListenerService

/**
 * What an app is playing, by the title it gives Android's own media controls: "Intro to Momentum"
 * in YouTube. Android ties that to notification access; Lucent reads no notification.
 */
class MediaTitles : NotificationListenerService() {
    companion object {
        fun isEnabled(ctx: Context): Boolean {
            val list = Settings.Secure.getString(ctx.contentResolver, "enabled_notification_listeners") ?: return false
            val me = ComponentName(ctx, MediaTitles::class.java)
            return list.split(':').any { ComponentName.unflattenFromString(it) == me }
        }

        private fun session(ctx: Context, pkg: String): MediaController? = runCatching {
            (ctx.getSystemService(Context.MEDIA_SESSION_SERVICE) as MediaSessionManager)
                .getActiveSessions(ComponentName(ctx, MediaTitles::class.java)).firstOrNull { it.packageName == pkg }
        }.getOrNull()

        /** The title, or "" when [pkg] shows nothing. Paused counts: the video is still open. */
        fun title(ctx: Context, pkg: String): String {
            if (!isEnabled(ctx)) return ""
            val c = session(ctx, pkg) ?: return ""
            when (c.playbackState?.state) {
                PlaybackState.STATE_PLAYING, PlaybackState.STATE_PAUSED, PlaybackState.STATE_BUFFERING -> {}
                else -> return ""
            }
            val m = c.metadata ?: return ""
            val t = (m.getText(MediaMetadata.METADATA_KEY_TITLE) ?: m.getText(MediaMetadata.METADATA_KEY_DISPLAY_TITLE))?.toString()?.trim().orEmpty()
            val by = m.getText(MediaMetadata.METADATA_KEY_ARTIST)?.toString()?.trim().orEmpty()
            return if (t.isEmpty()) "" else if (by.isEmpty()) t else "$t - $by"
        }

        /** Pauses a blocked app's player outright; without access, taking the sound pauses most. */
        fun pause(ctx: Context, pkg: String) {
            if (isEnabled(ctx)) runCatching { session(ctx, pkg)?.transportControls?.pause() }
        }
    }
}
