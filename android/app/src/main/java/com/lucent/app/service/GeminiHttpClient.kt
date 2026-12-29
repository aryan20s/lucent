package com.lucent.app.service

import java.net.HttpURLConnection
import java.net.URL

/**
 * Zero-dependency HTTPS client (no Retrofit/OkHttp overhead) for Gemini Decisions API & Gemini Helium.
 */
object GeminiHttpClient {
    fun postJson(endpointUrl: String, apiKey: String, jsonBody: String): String? {
        if (apiKey.isBlank()) return null
        val conn = (URL(endpointUrl).openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 4000
            readTimeout = if (":generateContent" in endpointUrl) 60000 else 10000 // an appeal thinks and may search first
            doOutput = true
            setRequestProperty("Content-Type", "application/json")
            setRequestProperty("x-goog-api-key", apiKey.trim())
        }
        return try {
            conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            if (conn.responseCode in 200..299) {
                conn.inputStream?.bufferedReader()?.use { it.readText() }
            } else {
                null
            }
        } catch (_: Throwable) {
            null
        } finally {
            conn.disconnect()
        }
    }
}
