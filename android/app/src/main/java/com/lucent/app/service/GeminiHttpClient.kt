package com.lucent.app.service

import java.net.HttpURLConnection
import java.net.URL

/**
 * Zero-dependency HTTPS client (no Retrofit/OkHttp overhead) for Gemini Decisions API & Gemini 4 Hydrogen.
 */
object GeminiHttpClient {
    fun postJson(endpointUrl: String, apiKey: String, jsonBody: String): String? {
        if (apiKey.isBlank()) return null
        val conn = (URL(endpointUrl).openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 4000
            readTimeout = 10000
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
