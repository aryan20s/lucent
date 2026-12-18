package com.lucent.app.ui

import com.lucent.app.LucentCore
import com.lucent.app.RepeatRule
import org.json.JSONObject

/**
 * Sample content for QA screenshots. Runs only on the in-memory QA database of a debug build
 * (MainActivity checks both), through the same save calls the app uses; nothing reaches disk.
 */
object QaSeed {
    private var done = false

    fun seed() {
        if (done || !LucentCore.qaMode) return
        done = true
        val today = Days.today()
        fun task(title: String, start: String, dur: Int, bucket: Int, strict: Int, rule: RepeatRule, tiny: String = "", launch: String = ""): String =
            LucentCore.nSaveTask(JSONObject().put("title", title).put("start_time", start).put("dur", dur).put("bucket", bucket)
                .put("strict", strict).put("repeat", rule.toJson()).put("start_date", today).put("tiny", tiny).put("launch", launch).toString())

        val study = task("Study Physics, Ch. 4", "09:00", 60, 0, 2, RepeatRule(freq = 2, weekdays = 0x3E), "Open the chapter and read one page")
        task("Write Lab Report", "14:00", 25, 0, 3, RepeatRule(), "Outline the results section", "docs.google.com")
        task("Sketch Practice", "18:30", 45, 1, 1, RepeatRule(), "Draw three quick gestures")
        task("Evening Run", "19:30", 30, 2, 1, RepeatRule(freq = 1))

        LucentCore.nSaveHabit(JSONObject().put("title", "Drink water and stretch").put("trigger", 1).toString())
        LucentCore.nSaveHabit(JSONObject().put("title", "Review the plan for tomorrow").put("trigger", 3).toString())

        fun shelf(kind: Int, title: String, progress: String = "", tiny: String = "") =
            LucentCore.nSaveShelf(JSONObject().put("kind", kind).put("title", title).put("progress", progress).put("tiny", tiny).toString())
        shelf(0, "Reply to lab partner", tiny = "Write the first sentence")
        shelf(1, "Nature documentary", "Ep 3")
        shelf(2, "Puzzle platformer", "Chapter 2")
        shelf(3, "Guitar: F chord", tiny = "Play it slowly ten times")

        LucentCore.nSaveService(JSONObject().put("name", "Short-Form Video").put("links", "youtube.com/shorts, tiktok.com")
            .put("limit_min", 15).put("checkin_min", 5).toString())
        LucentCore.nSaveService(JSONObject().put("name", "Social").put("links", "x.com, instagram.com").put("limit_min", 30).toString())
        LucentCore.nSaveCategoryRule(JSONObject().put("pattern", "blender").put("field", 0).put("bucket", 1).put("category", "3D Art").toString())

        LucentCore.startTask(study, false)
        LucentCore.nGuardSample(JSONObject().put("app", "com.android.chrome").put("label", "Chrome")
            .put("title", "Chrome").put("url", "https://en.wikipedia.org/wiki/Momentum").put("browser", true).toString())
    }
}
