package com.lucent.app.ui

import java.util.Calendar
import java.util.Locale

/** Calendar days as "YYYY-MM-DD" keys, the form the core stores (minSdk 24 has no java.time). */
object Days {
    fun key(c: Calendar): String =
        String.format(Locale.US, "%04d-%02d-%02d", c.get(Calendar.YEAR), c.get(Calendar.MONTH) + 1, c.get(Calendar.DAY_OF_MONTH))

    fun today(): String = key(Calendar.getInstance())

    fun parse(key: String): Calendar? {
        val m = Regex("^(\\d{4})-(\\d{2})-(\\d{2})$").find(key) ?: return null
        return Calendar.getInstance().apply {
            clear()
            set(m.groupValues[1].toInt(), m.groupValues[2].toInt() - 1, m.groupValues[3].toInt(), 12, 0)
        }
    }

    fun add(key: String, days: Int): String {
        val c = parse(key) ?: Calendar.getInstance()
        c.add(Calendar.DAY_OF_MONTH, days)
        return key(c)
    }

    /** 0 = Sunday .. 6 = Saturday, the core's weekday numbering. */
    fun weekday(key: String): Int = ((parse(key) ?: Calendar.getInstance()).get(Calendar.DAY_OF_WEEK) - 1)

    fun ymd(key: String): Triple<Int, Int, Int> {
        val c = parse(key) ?: Calendar.getInstance()
        return Triple(c.get(Calendar.YEAR), c.get(Calendar.MONTH), c.get(Calendar.DAY_OF_MONTH))
    }

    fun of(y: Int, month0: Int, d: Int): String = String.format(Locale.US, "%04d-%02d-%02d", y, month0 + 1, d)

    /** Minutes since local midnight, now. */
    fun nowMinute(): Int {
        val c = Calendar.getInstance()
        return c.get(Calendar.HOUR_OF_DAY) * 60 + c.get(Calendar.MINUTE)
    }

    val WEEKDAY_SHORT = listOf("Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat")
}
