package com.lucent.app.service

import android.content.Context
import android.os.Handler
import android.os.Looper
import com.lucent.app.LucentCore
import org.json.JSONObject
import java.util.concurrent.Executors

/**
 * Gemini access for the guard (Tier 3 decisions) and Hydrogen (Tier 4 appeals, exit reflections).
 * The key lives in this app's private preferences; QA runs never reach the network.
 */
object Ai {
    private const val PREFS = "lucent"
    private const val KEY = "gemini_api_key"
    private val pool = Executors.newFixedThreadPool(2)
    private val main = Handler(Looper.getMainLooper())

    fun key(ctx: Context): String =
        ctx.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(KEY, "").orEmpty()

    fun setKey(ctx: Context, key: String) {
        ctx.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(KEY, key.trim()).apply()
    }

    fun available(ctx: Context): Boolean = !LucentCore.qaMode && key(ctx).isNotBlank()

    private fun endpoint(kind: String): String = JSONObject(LucentCore.nGeminiEndpoints()).optString(kind)

    /** Posts [body] to the decisions or hydrogen endpoint; [done] runs on the main thread (null on failure). */
    fun post(ctx: Context, kind: String, body: String, done: (String?) -> Unit) {
        val k = key(ctx)
        if (LucentCore.qaMode || k.isBlank() || body.isBlank()) {
            main.post { done(null) }
            return
        }
        val url = endpoint(kind)
        pool.execute {
            val resp = runCatching { GeminiHttpClient.postJson(url, k, body) }.getOrNull()
            main.post { done(resp) }
        }
    }

    /** Runs a Tier 3 request from the guard ({context, target_key, norm, body}) and stores the verdict. */
    fun tier3(ctx: Context, req: JSONObject, done: (JSONObject) -> Unit = {}) {
        post(ctx, "decisions", req.optString("body")) { resp ->
            done(JSONObject(LucentCore.nApplyTier3(req.toString(), resp ?: "")))
        }
    }
}
