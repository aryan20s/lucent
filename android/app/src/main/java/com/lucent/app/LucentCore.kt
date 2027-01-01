package com.lucent.app

import android.content.Context
import com.lucent.app.ui.Browsers
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

data class PadTuning(
    var seed: String = "PAD-4F9A",
    var timbre: Int = 0,
    var minHz: Float = 200f,
    var maxHz: Float = 500f,
    var stepSec: Float = 0.42f,
    var noteCount: Int = 4,
    var attackSec: Float = 0.22f,
    var releaseSec: Float = 1.9f,
    var warmthHz: Float = 600f
) {
    /** Copies the shape of the sound (everything but seed and timbre) from [o]. */
    fun copyTuningFrom(o: PadTuning) {
        minHz = o.minHz
        maxHz = o.maxHz
        stepSec = o.stepSec
        noteCount = o.noteCount
        attackSec = o.attackSec
        releaseSec = o.releaseSec
        warmthHz = o.warmthHz
    }

    /** Restores the default shape; seed and timbre are kept. */
    fun resetTuning() = copyTuningFrom(DEFAULT)

    /** Whether the shape differs from the default pad (seed and timbre aside). */
    val tuned: Boolean
        get() = minHz != DEFAULT.minHz || maxHz != DEFAULT.maxHz || stepSec != DEFAULT.stepSec ||
            noteCount != DEFAULT.noteCount || attackSec != DEFAULT.attackSec ||
            releaseSec != DEFAULT.releaseSec || warmthHz != DEFAULT.warmthHz

    fun toJson(): JSONObject = JSONObject()
        .put("seed", seed).put("timbre", timbre).put("min_hz", minHz.toDouble()).put("max_hz", maxHz.toDouble())
        .put("step_sec", stepSec.toDouble()).put("notes", noteCount).put("attack", attackSec.toDouble())
        .put("release", releaseSec.toDouble()).put("warmth", warmthHz.toDouble())

    companion object {
        val DEFAULT = PadTuning()

        fun from(o: JSONObject?): PadTuning {
            if (o == null) return PadTuning()
            return PadTuning(
                seed = o.optString("seed", DEFAULT.seed).ifEmpty { DEFAULT.seed },
                timbre = o.optInt("timbre", 0),
                minHz = o.optDouble("min_hz", 200.0).toFloat(),
                maxHz = o.optDouble("max_hz", 500.0).toFloat(),
                stepSec = o.optDouble("step_sec", 0.42).toFloat(),
                noteCount = o.optInt("notes", 4),
                attackSec = o.optDouble("attack", 0.22).toFloat(),
                releaseSec = o.optDouble("release", 1.9).toFloat(),
                warmthHz = o.optDouble("warmth", 600.0).toFloat()
            )
        }
    }
}

/** How a block repeats (an RRULE subset; see core RepeatRule). weekdays: bit 0 = Sunday. */
data class RepeatRule(
    val freq: Int = 0,      // 0 once, 1 daily, 2 weekly, 3 monthly
    val interval: Int = 1,
    val weekdays: Int = 0,
    val monthly: Int = 0,   // 0 day of month, 1 nth weekday, 2 last weekday
    val end: Int = 0,       // 0 never, 1 until, 2 count
    val until: String = "",
    val count: Int = 0
) {
    fun toJson(): JSONObject = JSONObject().put("freq", freq).put("interval", interval).put("weekdays", weekdays)
        .put("monthly", monthly).put("end", end).put("until", until).put("count", count)

    companion object {
        fun from(o: JSONObject?): RepeatRule = if (o == null) RepeatRule() else RepeatRule(
            o.optInt("freq"), o.optInt("interval", 1).coerceAtLeast(1), o.optInt("weekdays"), o.optInt("monthly"),
            o.optInt("end"), o.optString("until"), o.optInt("count")
        )
    }
}

data class Occurrence(val start: Int, val dur: Int, val moved: Boolean, val seriesDay: String, val day: String, val epoch: Long)

data class TaskItem(
    val id: String,
    val title: String,
    val startTime: String,
    val dur: Int,
    val strict: Int,
    val bucket: Int,
    val tiny: String,
    val launch: String,
    val allowed: MatchRules,
    val allowedSummary: String,
    val startDate: String,
    val completed: Boolean,
    val active: Boolean,
    val status: String,
    val doneToday: Boolean,
    val rule: RepeatRule,
    val pad: PadTuning,
    val firstDay: String,
    val repeatLabel: String,
    val today: Occurrence?,
    val nextLabel: String,
    val steps: List<String> = emptyList(),
    val description: String = ""
) {
    val repeating: Boolean get() = rule.freq != 0

    companion object {
        fun from(o: JSONObject): TaskItem {
            val t = o.optJSONObject("today")
            return TaskItem(
                id = o.optString("id"), title = o.optString("title"), startTime = o.optString("start_time"),
                dur = o.optInt("dur", 30), strict = o.optInt("strict", 2), bucket = o.optInt("bucket"),
                tiny = o.optString("tiny"), launch = o.optString("launch"), allowed = MatchRules.from(o.optJSONObject("allowed")),
                allowedSummary = o.optString("allowed_summary"),
                startDate = o.optString("start_date"), completed = o.optBoolean("completed"),
                active = o.optBoolean("active"), status = o.optString("status"), doneToday = o.optBoolean("done_today"),
                rule = RepeatRule.from(o.optJSONObject("repeat")), pad = PadTuning.from(o.optJSONObject("pad")),
                firstDay = o.optString("first_day"), repeatLabel = o.optString("repeat_label"),
                today = t?.let {
                    Occurrence(it.optInt("start"), it.optInt("dur"), it.optBoolean("moved"), it.optString("series_day"),
                        it.optString("day"), it.optLong("epoch"))
                },
                nextLabel = o.optString("next_label"), steps = strings(o.optJSONArray("steps")), description = o.optString("description")
            )
        }
    }
}

/** A JSON array of strings. */
fun strings(a: JSONArray?): List<String> = if (a == null) emptyList() else (0 until a.length()).map { a.getString(it) }

/** One block occurrence on a calendar day. */
data class AgendaItem(
    val taskId: String, val title: String, val start: Int, val dur: Int, val moved: Boolean,
    val seriesDay: String, val day: String, val bucket: Int, val strict: Int,
    val repeating: Boolean, val done: Boolean, val active: Boolean
)

data class HabitItem(
    val id: String, val title: String, val tiny: String, val launch: String,
    val trigger: Int, val bucket: Int, val enabled: Boolean, val pad: PadTuning
)

/** One of the user's own lists in Personal Shelves. [bucket]: what time on its items counts as, 0 Work, 1 Hobby, 2 Fun. */
data class Shelf(val id: Int, val name: String, val bucket: Int)

data class ShelfItem(
    val id: String,
    val shelf: Int,
    val bucket: Int, // its shelf's
    val title: String,
    val estMinutes: Int,
    val energy: String,
    val progress: String,
    val launchTarget: String,
    val tinyAction: String,
    val due: String,
    val dueLabel: String,
    val steps: List<String> = emptyList()
) {
    companion object {
        fun from(o: JSONObject) = ShelfItem(
            o.optString("id"), o.optInt("shelf"), o.optInt("bucket"), o.optString("title"), o.optInt("est", 25),
            o.optString("energy"), o.optString("progress"), o.optString("launch"), o.optString("tiny"),
            o.optString("due"), o.optString("due_label"), strings(o.optJSONArray("steps"))
        )
    }
}

/** Something to do that has no time today: an unfinished block of an earlier day, or a Work shelf item. */
data class PlanItem(
    val id: String, val isTask: Boolean, val title: String, val step: String, val launch: String,
    val minutes: Int, val due: String, val note: String, val bucket: Int,
    val steps: List<String> = emptyList()
) {
    companion object {
        fun from(o: JSONObject) = PlanItem(o.optString("id"), o.optBoolean("task"), o.optString("title"), o.optString("step"),
            o.optString("launch"), o.optInt("minutes", 25), o.optString("due"), o.optString("note"), o.optInt("bucket"),
            strings(o.optJSONArray("steps")))

        fun list(a: JSONArray?): List<PlanItem> = if (a == null) emptyList() else (0 until a.length()).map { from(a.getJSONObject(it)) }
    }
}

/** What to do now: a block of today ([timed]) or something waiting. [when]: "missed at 14:00", "due today". */
data class NextUp(val item: PlanItem, val timed: Boolean, val whenText: String)

/** A combination: what all of its filled fields match. */
data class MatchAll(val exe: String = "", val title: String = "", val url: String = "", val pkg: String = "") {
    val isEmpty: Boolean get() = exe.isBlank() && title.isBlank() && url.isBlank() && pkg.isBlank()

    companion object {
        const val MAX = 6 // rule_match::kMaxAll

        /** As the core writes them: one a line, its fields apart by U+001F. */
        fun toText(all: List<MatchAll>): String = all.joinToString("\n") { listOf(it.exe, it.title, it.url, it.pkg).joinToString("\u001F") }

        fun fromText(s: String): List<MatchAll> = s.split('\n').filter { it.isNotEmpty() }.map { line ->
            val f = line.split('\u001F')
            MatchAll(f[0], f.getOrElse(1) { "" }, f.getOrElse(2) { "" }, f.getOrElse(3) { "" })
        }
    }
}

/** What a limit, a whitelist or a category matches, and what it leaves out, by kind. One matcher in the core reads it. */
data class MatchRules(
    val exe: String = "", val title: String = "", val url: String = "", val pkg: String = "",
    val notExe: String = "", val notTitle: String = "", val notUrl: String = "", val notPkg: String = "",
    val all: List<MatchAll> = emptyList()
) {
    /** Match and except of each kind, in dialog order. */
    fun fields(): List<String> = listOf(exe, notExe, title, notTitle, url, notUrl, pkg, notPkg)

    val isEmpty: Boolean get() = fields().all { it.isEmpty() } && all.all { it.isEmpty }

    fun toJson(): JSONObject = JSONObject().put("exe", exe).put("title", title).put("url", url).put("package", pkg)
        .put("not_exe", notExe).put("not_title", notTitle).put("not_url", notUrl).put("not_package", notPkg)
        .put("all", MatchAll.toText(all))

    companion object {
        fun of(f: List<String>, all: List<MatchAll>) = MatchRules(f[0], f[2], f[4], f[6], f[1], f[3], f[5], f[7], all)

        fun from(o: JSONObject?) = if (o == null) MatchRules() else MatchRules(
            o.optString("exe"), o.optString("title"), o.optString("url"), o.optString("package"),
            o.optString("not_exe"), o.optString("not_title"), o.optString("not_url"), o.optString("not_package"), MatchAll.fromText(o.optString("all")))
    }
}

/** Rules checked while they are edited: the field to fix and why, or the 7-day preview. [problemSet]: the combination it is in, or -1. */
data class RulesCheck(
    val problemField: String, val problemInExclude: Boolean, val problem: String,
    val totalSec: Long, val rows: List<Pair<String, Long>>, val excludedSec: Long, val excludedRows: List<Pair<String, Long>>,
    val problemSet: Int = -1
)

data class RecentApp(val app: String, val seconds: Long) {
    val isExe: Boolean get() = app.endsWith(".exe", ignoreCase = true)
}

/** [id] is empty for a rule that is not saved yet. [bucket]: 0 Work, 1 Hobby, 2 Fun, 3 Mindless Drift. [limitSec]: 0 blocks always, below 0 is no limit. */
data class CategoryRuleItem(
    val id: String, val name: String, val rules: MatchRules, val matches: String, val exclusions: String,
    val category: String, val bucket: Int, val limitSec: Int, val checkinSec: Int, val allowOffDuty: Boolean = false
) {
    val hasLimit: Boolean get() = limitSec >= 0

    companion object {
        fun from(o: JSONObject) = CategoryRuleItem(o.optString("id"), o.optString("name"), MatchRules.from(o.optJSONObject("rules")),
            o.optString("matches"), o.optString("exclusions"), o.optString("category"), o.optInt("bucket"),
            o.optInt("limit_sec", -1), o.optInt("checkin_sec"), o.optBoolean("allow_off_duty"))
    }
}

/** A rule in the list: [seconds] over the last 7 days, [usedSec] today toward its limit. */
data class CategoryRow(val rule: CategoryRuleItem, val seconds: Long, val usedSec: Long)

/** An app or site no category rule covers. */
data class LooseItem(val label: String, val isSite: Boolean, val seconds: Long)

/** The Categories tab as the core worked it out. [counts]: all, Work, Hobby, Fun, Drift. */
data class CategoryView(
    val rows: List<CategoryRow>, val counts: List<Int>, val loose: List<LooseItem>, val looseSeconds: Long, val total: Int
)

data class ExitRecord(val id: Long, val time: String, val title: String, val reason: String, val reflection: String)

data class SessionState(
    val active: Boolean = false,
    val running: Boolean = false,
    val tinyMode: Boolean = false,
    val softEnded: Boolean = false,
    val taskId: String = "",
    val source: String = "",
    val title: String = "",
    val context: String = "",
    val tinyAction: String = "",
    val launchTarget: String = "",
    val bucket: Int = 0,
    val strict: Int = 1,
    val remainingSec: Int = 0,
    val totalSec: Int = 0,
    val elapsedSec: Int = 0,
    val pad: PadTuning = PadTuning(),
    val checklist: List<Check> = emptyList(),
    val nextStep: Int = -1, // the one to do now
    val canCancel: Boolean = false, // Gentle at any time, a strict block in its first minute
    val pauseLabel: String = "",   // "Pause (2 left)"
    val pauseProblem: String = "", // why it cannot be paused now
    val pausesLeft: Int = 0,
    val pauseLimited: Boolean = true, // a Gentle block pauses as often and as long as one likes
    val heldTitle: String = "", // the block on hold while this habit runs
    val heldTask: String = "",
    val guardStrict: Int = 0    // how strict the block is whose blocking is on, this one or the one on hold
) {
    data class Check(val text: String, val done: Boolean)

    val allTicked: Boolean get() = checklist.isNotEmpty() && checklist.all { it.done }

    /** A Focused or Lockdown block whose time is not up: nothing else may take its place. */
    val isStrict: Boolean get() = guardStrict != 0

    /** A Lockdown block whose time is not up: only Emergency Exit ends it early. */
    val isLocked: Boolean get() = guardStrict == 3

    /** Whether [id] is the block that runs, or waits behind a habit. */
    fun isFor(id: String?): Boolean = active && !id.isNullOrEmpty() && (taskId == id || heldTask == id)

    /** This very session is the Lockdown block, not a habit in front of it. */
    val ownLocked: Boolean get() = isLocked && heldTitle.isEmpty()

    companion object {
        fun from(o: JSONObject) = SessionState(
            o.optBoolean("active"), o.optBoolean("running"), o.optBoolean("tiny"), o.optBoolean("soft_ended"),
            o.optString("task_id"), o.optString("source"), o.optString("title"), o.optString("context"),
            o.optString("tiny_action"), o.optString("launch"), o.optInt("bucket"), o.optInt("strict", 1),
            o.optInt("remaining"), o.optInt("total"), o.optInt("elapsed"), PadTuning.from(o.optJSONObject("pad")),
            (o.optJSONArray("checklist") ?: JSONArray()).let { a -> (0 until a.length()).map { i -> a.getJSONObject(i).let { Check(it.optString("text"), it.optBoolean("done")) } } },
            o.optInt("next", -1), o.optBoolean("can_cancel"),
            o.optString("pause_label"), o.optString("pause_problem"), o.optInt("pauses_left"), o.optBoolean("pause_limited", true), o.optString("held_title"), o.optString("held_task"), o.optInt("guard_strict")
        )
    }
}

/** A reminder as the core produced it; [json] travels in intents unchanged. */
data class ReminderData(
    val json: String,
    val id: String,
    val sourceId: String,
    val isHabit: Boolean,
    val title: String,
    val tinyAction: String,
    val launchTarget: String,
    val strict: Int,
    val bucket: Int,
    val durationMinutes: Int,
    val reason: String,
    val fireEpochSec: Long,
    val pad: PadTuning,
    val anchor: String // what it was for; reason also tells how late it is
) {
    companion object {
        fun parse(raw: String?): ReminderData? {
            if (raw.isNullOrBlank()) return null
            return runCatching { from(JSONObject(raw)) }.getOrNull()
        }

        fun from(o: JSONObject) = ReminderData(
            o.toString(), o.optString("id"), o.optString("source_id"), o.optBoolean("habit"), o.optString("title"),
            o.optString("tiny"), o.optString("launch"), o.optInt("strict", 1), o.optInt("bucket"),
            o.optInt("dur", 25), o.optString("reason"), o.optLong("fire"), PadTuning.from(o.optJSONObject("pad")), o.optString("anchor")
        )

        fun list(raw: String?): List<ReminderData> {
            if (raw.isNullOrBlank()) return emptyList()
            val arr = runCatching { JSONArray(raw) }.getOrNull() ?: return emptyList()
            return (0 until arr.length()).map { from(arr.getJSONObject(it)) }
        }
    }
}

data class Settings(
    val sightline: Boolean = true,
    val offDuty: Boolean = false,
    val tracking: Boolean = true,
    val enforcement: Boolean = true,
    val fullscreen: Boolean = true,
    val resetHour: Int = 4,
    val goalWindow: Int = 20,
    val goalTarget: Int = 75,
    val goalBaseline: Int = 15,
    val morningPlan: Boolean = true,
    val timeChecks: Boolean = true,
    val taskFrom: Int = 9 * 60,
    val taskTo: Int = 22 * 60,
    val closedUntil: Long = 0
) {
    /** Lucent is paused as a whole: nothing reminds, asks or blocks. */
    val closed: Boolean get() = closedUntil > System.currentTimeMillis() / 1000
    val resetTime: String get() = String.format(java.util.Locale.US, "%02d:00", resetHour)
}

object LucentCore {
    init {
        System.loadLibrary("lucent_jni")
    }

    // Setup and sound
    @JvmStatic external fun nInit(dbPath: String, statePath: String): Boolean
    @JvmStatic external fun nativeRandomSeed(): String
    @JvmStatic external fun nativeComputeMotifNorms(
        seed: String, timbre: Int, minHz: Float, maxHz: Float,
        stepSec: Float, notes: Int, attack: Float, release: Float, warmthHz: Float
    ): FloatArray
    @JvmStatic external fun nativeSynthesizePadPcm16(
        seed: String, timbre: Int, minHz: Float, maxHz: Float,
        stepSec: Float, notes: Int, attack: Float, release: Float, warmthHz: Float,
        sampleRate: Int
    ): ShortArray

    // Settings and lists
    @JvmStatic external fun nSettings(): String
    @JvmStatic external fun nSaveSettings(json: String)
    @JvmStatic external fun nTasks(): String
    @JvmStatic external fun nTask(id: String): String
    @JvmStatic external fun nOccurrencesOn(day: String): String
    @JvmStatic external fun nDayLabel(day: String): String
    @JvmStatic external fun nComposerHints(json: String): String
    @JvmStatic external fun nHabits(): String
    @JvmStatic external fun nShelves(): String
    @JvmStatic external fun nExits(): String
    @JvmStatic external fun nGuardStatus(): String

    // Saves and deletes (one Undo slot)
    @JvmStatic external fun nSaveTask(json: String): String
    @JvmStatic external fun nDeleteTask(id: String)
    @JvmStatic external fun nSkipTaskDay(id: String, seriesDay: String)
    @JvmStatic external fun nMoveTaskDay(id: String, seriesDay: String, day: String, start: Int, dur: Int): String
    @JvmStatic external fun nUndo(): Boolean
    @JvmStatic external fun nSaveHabit(json: String): String
    @JvmStatic external fun nDeleteHabit(id: String)
    @JvmStatic external fun nSetHabitEnabled(id: String, enabled: Boolean)
    @JvmStatic external fun nSaveShelf(json: String): String
    @JvmStatic external fun nDeleteShelf(id: String)
    @JvmStatic external fun nShelfLists(): String
    @JvmStatic external fun nSaveShelfList(json: String): String
    @JvmStatic external fun nDeleteShelfList(id: Int)
    @JvmStatic external fun nAdvanceShelf(id: String): String
    @JvmStatic external fun nCheckRules(json: String): String
    @JvmStatic external fun nRecentApps(): String
    @JvmStatic external fun nAddApp(text: String, app: String): String
    @JvmStatic external fun nCategoryRuleFor(label: String, isSite: Boolean): String
    @JvmStatic external fun nSaveCategoryRule(json: String): Int
    @JvmStatic external fun nDeleteCategoryRule(id: String): Int
    @JvmStatic external fun nCategoryView(text: String, bucket: Int, limited: Boolean, sort: Int, descending: Boolean, skipApps: String, fresh: Boolean): String
    @JvmStatic external fun nCategorize(label: String, isSite: Boolean, bucket: Int): String
    @JvmStatic external fun nClearAllData()

    // The focus session
    @JvmStatic external fun nSession(): String
    @JvmStatic external fun nTick(): String
    @JvmStatic external fun nStartTask(id: String, tiny: Boolean): Boolean
    @JvmStatic external fun nStartAdHoc(json: String): Boolean
    @JvmStatic external fun nResume()
    @JvmStatic external fun nToggleStep(index: Int)
    @JvmStatic external fun nAddStep(text: String)
    @JvmStatic external fun nSplitList(text: String): String
    @JvmStatic external fun nPauseFor(minutes: Int, note: String): Boolean
    @JvmStatic external fun nExtend(mins: Int)
    @JvmStatic external fun nShrink(secs: Int)
    @JvmStatic external fun nComplete(): String
    @JvmStatic external fun nMarkNotDone(id: String, day: String, start: Int): Boolean
    @JvmStatic external fun nStop(logPartial: Boolean)
    @JvmStatic external fun nCancel(): Int
    @JvmStatic external fun nParkCount(): Int
    @JvmStatic external fun nPark()
    @JvmStatic external fun nSuggestion(preferFun: Boolean, index: Int): String
    @JvmStatic external fun nUtilityUnlock()
    @JvmStatic external fun nEmergencyExit(reason: String): String
    @JvmStatic external fun nSaveExitReflection(id: Long, body: String): String

    // Plan Today, To Do and the prompts
    @JvmStatic external fun nOffer(json: String): String
    @JvmStatic external fun nAct(json: String): String
    @JvmStatic external fun nNextWake(): Long
    @JvmStatic external fun nTodo(): String
    @JvmStatic external fun nTodoAdd(text: String, step: String): String
    @JvmStatic external fun nQuickEntry(text: String): String
    @JvmStatic external fun nSetStep(id: String, step: String): Boolean
    @JvmStatic external fun nPlanView(picks: String): String
    @JvmStatic external fun nPlanCommit(picks: String, start: Boolean): String
    @JvmStatic external fun nPlanLater()
    @JvmStatic external fun nNextAt(minute: Int): Long
    @JvmStatic external fun nDayOff(): Boolean
    @JvmStatic external fun nDaysOff(): String
    @JvmStatic external fun nResumeFocus()
    @JvmStatic external fun nClose(untilTomorrow: Boolean): Boolean
    @JvmStatic external fun nReopen()

    // Reminders
    @JvmStatic external fun nNextAlarm(): String
    @JvmStatic external fun nFireAnchor(trigger: Int): String
    @JvmStatic external fun nAnswered(sourceId: String, habit: Boolean)
    @JvmStatic external fun nHabitBack(sourceId: String, at: Long, minutes: Int, anchor: String): Boolean
    @JvmStatic external fun nBusy(): String
    @JvmStatic external fun nAfterThis(sourceId: String, habit: Boolean)
    @JvmStatic external fun nStartTaskNow(id: String): Boolean
    @JvmStatic external fun nCollectDue(): String
    @JvmStatic external fun nTakeDue(): String
    @JvmStatic external fun nSnoozeTask(id: String): Int
    @JvmStatic external fun nSightline(): String
    @JvmStatic external fun nNextLabel(): String

    // Guard
    @JvmStatic external fun nGuardSample(json: String): String
    @JvmStatic external fun nGuardFlush(finalize: Boolean)
    @JvmStatic external fun nCheckinAck(serviceId: String, mark: Int)
    @JvmStatic external fun nAllowOnce(context: String, cacheTarget: String)
    @JvmStatic external fun nApplyTier3(request: String, body: String): String
    @JvmStatic external fun nAppealRequest(json: String): String
    @JvmStatic external fun nApplyAppeal(json: String, body: String): String
    @JvmStatic external fun nGeminiEndpoints(): String

    // Statistics
    @JvmStatic external fun nProgress(rangeDays: Int): String
    @JvmStatic external fun nActivity(rangeDays: Int, filter: String): String
    @JvmStatic external fun nBlocked(rangeDays: Int): String
    @JvmStatic external fun nDigest(rangeDays: Int): String
    @JvmStatic external fun nQaActivity(app: String, title: String, url: String, startEpochSec: Long, seconds: Int)

    @Volatile var dbInitialized = false
        private set

    /** True when this process runs on the isolated in-memory QA database. */
    @Volatile var qaMode = false
        private set

    /** The default reminder sound (Settings), edited in place by the tune panel. */
    val tuning = PadTuning()
    var settings = Settings()
        private set

    /**
     * Opens the database once per process. [qa] uses an in-memory database that is never written
     * to disk, for screenshots; it only takes effect when it is the process's first open.
     */
    fun ensureInit(ctx: Context, qa: Boolean = false) {
        if (dbInitialized) return
        synchronized(this) {
            if (dbInitialized) return
            if (qa) {
                nInit(":memory:", "")
                qaMode = true
            } else {
                val dir = ctx.applicationContext.filesDir
                // Without its database the app would run and lose everything: MainActivity says so and
                // stops, and the next call tries again
                if (!nInit(File(dir, "lucent.db").absolutePath, File(dir, "session.json").absolutePath)) return
            }
            dbInitialized = true
            loadSettings()
        }
    }

    fun loadSettings() {
        val o = JSONObject(nSettings())
        settings = Settings(
            sightline = o.optBoolean("sightline", true),
            offDuty = o.optBoolean("off_duty"),
            tracking = o.optBoolean("tracking", true),
            enforcement = o.optBoolean("enforcement", true),
            fullscreen = o.optBoolean("fullscreen", true),
            resetHour = o.optInt("reset_hour", 4),
            goalWindow = o.optInt("goal_window", 20),
            goalTarget = o.optInt("goal_target", 75),
            goalBaseline = o.optInt("goal_baseline", 15),
            morningPlan = o.optBoolean("morning_plan", true),
            timeChecks = o.optBoolean("time_checks", true),
            taskFrom = o.optInt("task_from", 9 * 60),
            taskTo = o.optInt("task_to", 22 * 60),
            closedUntil = o.optLong("closed_until")
        )
        val p = PadTuning.from(o.optJSONObject("pad"))
        tuning.seed = p.seed
        tuning.timbre = p.timbre
        tuning.copyTuningFrom(p)
    }

    fun saveSettings(change: JSONObject) {
        nSaveSettings(change.toString())
        loadSettings()
    }

    fun saveDefaultPad() = saveSettings(JSONObject().put("pad", tuning.toJson()))

    fun resetTuning() {
        tuning.resetTuning()
        saveDefaultPad()
    }

    // ---- Lists --------------------------------------------------------------------------------

    private fun objects(raw: String): List<JSONObject> {
        val arr = runCatching { JSONArray(raw) }.getOrNull() ?: return emptyList()
        return (0 until arr.length()).map { arr.getJSONObject(it) }
    }

    fun tasks(): List<TaskItem> = objects(nTasks()).map { TaskItem.from(it) }

    fun task(id: String): TaskItem? = nTask(id).takeIf { it.isNotBlank() }?.let { TaskItem.from(JSONObject(it)) }

    fun agenda(day: String): List<AgendaItem> = objects(nOccurrencesOn(day)).map {
        AgendaItem(
            it.optString("task_id"), it.optString("title"), it.optInt("start"), it.optInt("dur"),
            it.optBoolean("moved"), it.optString("series_day"), it.optString("day"), it.optInt("bucket"),
            it.optInt("strict", 2), it.optBoolean("repeating"), it.optBoolean("done"), it.optBoolean("active")
        )
    }

    fun habits(): List<HabitItem> = objects(nHabits()).map {
        HabitItem(
            it.optString("id"), it.optString("title"), it.optString("tiny"), it.optString("launch"),
            it.optInt("trigger"), it.optInt("bucket"), it.optBoolean("enabled", true), PadTuning.from(it.optJSONObject("pad"))
        )
    }

    fun shelfLists(): List<Shelf> = objects(nShelfLists()).map { Shelf(it.optInt("id"), it.optString("name"), it.optInt("bucket")) }

    fun shelves(): List<ShelfItem> = objects(nShelves()).map { ShelfItem.from(it) }

    fun checkRules(rules: MatchRules, whitelist: Boolean, preview: Boolean): RulesCheck {
        val o = JSONObject(nCheckRules(JSONObject().put("rules", rules.toJson()).put("whitelist", whitelist)
            .put("browsers", Browsers.URL_BAR_IDS.keys.joinToString(",")).put("preview", preview).toString()))
        fun rows(key: String): List<Pair<String, Long>> {
            val arr = o.optJSONArray(key) ?: JSONArray()
            return (0 until arr.length()).map { arr.getJSONObject(it).let { r -> r.optString("text") to r.optLong("sec") } }
        }
        return RulesCheck(o.optString("field"), o.optBoolean("exclude"), o.optString("message"),
            o.optLong("total_sec"), rows("rows"), o.optLong("excluded_sec"), rows("excluded_rows"), o.optInt("set", -1))
    }

    fun recentApps(): List<RecentApp> = objects(nRecentApps()).map { RecentApp(it.optString("app"), it.optLong("sec")) }

    /** [fresh] reads the last 7 days again; while typing a search, the times already read are kept. */
    fun categoryView(text: String, bucket: Int, limited: Boolean, sort: Int, descending: Boolean, skipApps: Collection<String>, fresh: Boolean): CategoryView {
        val o = JSONObject(nCategoryView(text, bucket, limited, sort, descending, skipApps.joinToString(","), fresh))
        fun list(key: String) = (o.optJSONArray(key) ?: JSONArray()).let { a -> (0 until a.length()).map { a.getJSONObject(it) } }
        val counts = o.optJSONArray("counts") ?: JSONArray()
        return CategoryView(
            list("rows").map { CategoryRow(CategoryRuleItem.from(it.getJSONObject("rule")), it.optLong("seconds"), it.optLong("used_sec")) },
            (0 until counts.length()).map { counts.getInt(it) },
            list("loose").map { LooseItem(it.optString("label"), it.optBoolean("site"), it.optLong("seconds")) },
            o.optLong("loose_seconds"), o.optInt("total")
        )
    }

    /** The rule a tapped app or site is categorized by: its own, or a new one that names it. */
    fun categoryRuleFor(label: String, isSite: Boolean): CategoryRuleItem =
        CategoryRuleItem.from(JSONObject(nCategoryRuleFor(label, isSite)))

    fun exits(): List<ExitRecord> = objects(nExits()).map {
        ExitRecord(it.optLong("id"), it.optString("time"), it.optString("title"), it.optString("reason"), it.optString("reflection"))
    }

    fun session(): SessionState = SessionState.from(JSONObject(nSession()))

    fun suggestion(preferFun: Boolean, index: Int): ShelfItem? =
        nSuggestion(preferFun, index).takeIf { it.isNotBlank() }?.let { ShelfItem.from(JSONObject(it)) }

    /** What waits to be done, and what is next. */
    fun todo(): Pair<List<PlanItem>, NextUp?> {
        val o = JSONObject(nTodo())
        val n = o.optJSONObject("next")
        return PlanItem.list(o.optJSONArray("items")) to
            n?.let { NextUp(PlanItem.from(it.getJSONObject("item")), it.optBoolean("timed"), it.optString("when")) }
    }

    fun nextAlarm(): ReminderData? = ReminderData.parse(nNextAlarm())

    fun utilitySecondsLeft(): Int = JSONObject(nGuardStatus()).optInt("utility_left")

    // ---- Actions ------------------------------------------------------------------------------

    fun startAdHoc(
        title: String, tiny: String, launch: String, bucket: Int, durMin: Int, tiny5m: Boolean,
        strict: Int = 1, source: String = "ad_hoc", anchor: String = "", pad: PadTuning? = null, steps: List<String> = emptyList()
    ): Boolean {
        val o = JSONObject().put("title", title).put("tiny", tiny).put("launch", launch).put("bucket", bucket)
            .put("dur", durMin).put("tiny5", tiny5m).put("strict", strict).put("source", source).put("anchor", anchor)
            .put("more_steps", steps.drop(1).joinToString("\n"))
        if (pad != null) o.put("pad", pad.toJson())
        val ok = nStartAdHoc(o.toString())
        loadSettings()
        return ok
    }

    fun startTask(id: String, tiny: Boolean): Boolean {
        val ok = nStartTask(id, tiny)
        loadSettings()
        return ok
    }

    /**
     * Starts what a reminder offers: its block, or the habit as a short ad-hoc session. False while a
     * strict block runs, which has to be ended first.
     */
    fun startReminder(r: ReminderData, tiny: Boolean): Boolean =
        if (!r.isHabit && r.sourceId.isNotEmpty() && task(r.sourceId) != null) {
            startTask(r.sourceId, tiny)
        } else {
            startAdHoc(
                r.title, r.tinyAction, r.launchTarget, r.bucket, r.durationMinutes, tiny, r.strict,
                if (r.isHabit) "habit" else "ad_hoc", if (r.isHabit) r.anchor else "", r.pad
            )
        }

    /** Start Now over a running block: a habit puts it on hold, another block ends it, also in Lockdown. */
    fun startNow(r: ReminderData): Boolean = (if (r.isHabit) startReminder(r, false) else nStartTaskNow(r.sourceId)).also { loadSettings() }

    /** What a reminder has to wait for or end: a strict block's name and minutes left; [over] waits to be told whether it was finished. */
    data class Busy(val title: String, val minutes: Int, val over: Boolean)

    fun busy(): Busy? = nBusy().takeIf { it.isNotEmpty() }?.let { JSONObject(it) }?.let { Busy(it.optString("title"), it.optInt("min"), it.optBoolean("over")) }

    /** A pasted list as steps, without bullets and numbers. */
    fun splitList(text: String): List<String> = strings(JSONArray(nSplitList(text)))

    fun randomSeed(): String = nativeRandomSeed()

    fun computeMotif(cfg: PadTuning = tuning): FloatArray =
        nativeComputeMotifNorms(cfg.seed, cfg.timbre, cfg.minHz, cfg.maxHz, cfg.stepSec, cfg.noteCount, cfg.attackSec, cfg.releaseSec, cfg.warmthHz)

    // ---- Labels shared by every screen ----------------------------------------------------------

    fun strictLabel(v: Int): String = when (v) {
        1 -> "Gentle"
        3 -> "Lockdown"
        4 -> "Rest"
        else -> "Focused"
    }

    fun bucketLabel(v: Int): String = when (v) {
        1 -> "Hobby"
        2 -> "Fun"
        3 -> "Rest"
        else -> "Work"
    }

    fun triggerLabel(v: Int): String = when (v) {
        1 -> "System Unlock"
        2 -> "Idle 15 min"
        3 -> "After Block"
        4 -> "Home Wi-Fi"
        5 -> "Morning Unlock"
        else -> "Clock"
    }

    /** To-Watch, whose items count episodes unless told otherwise. */
    const val WATCH_SHELF = 1
    val TIMBRES = listOf("Warm", "Glass", "Velvet", "Drift")
}
