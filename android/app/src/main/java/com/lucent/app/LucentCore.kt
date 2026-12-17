package com.lucent.app

import android.content.Context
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
    var warmthHz: Float = 600f // User-chosen default warmth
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

    companion object {
        val DEFAULT = PadTuning()
    }
}

data class TaskItem(
    val id: String,
    val startTime: String,
    val endTime: String,
    val durationMinutes: Int,
    val title: String,
    val tinyAction: String,
    val launchTarget: String,
    val strictness: String, // Gentle | Focused | Lockdown | Rest
    val bucket: String,     // Work | Hobby | Fun | Rest
    var seed: String,
    var timbre: Int,
    var completed: Boolean = false,
    var active: Boolean = false,
    var status: String = "scheduled"
)

data class QuotaService(
    val id: String,
    val name: String,
    val links: String,
    var usedMin: Int,
    val limitMin: Int,
    val onTaskExempt: Boolean = false
)

data class ShelfItem(
    val id: String,
    val kind: Int, // 0=Pending, 1=To-Watch, 2=To-Play, 3=Hobbies
    val title: String,
    val estMinutes: Int,
    val energy: String,
    var progress: String,
    val launchTarget: String,
    val tinyAction: String
)

data class ReminderData(
    val id: String,
    val sourceId: String,
    val isHabit: Boolean,
    val title: String,
    val tinyAction: String,
    val launchTarget: String,
    val strictness: String,
    val bucket: String,
    val durationMinutes: Int,
    val seed: String,
    val timbre: Int,
    val reason: String,
    val fireEpochSec: Long
)

data class SessionState(
    val active: Boolean = false,
    val running: Boolean = false,
    val tinyMode: Boolean = false,
    val softEnded: Boolean = false,
    val taskId: String = "",
    val title: String = "",
    val tinyAction: String = "",
    val launchTarget: String = "",
    val bucket: String = "Work",
    val strictness: String = "Focused",
    val remainingSec: Int = 0,
    val totalSec: Int = 0
)

data class GuardResult(val allowed: Boolean, val source: String, val confidencePct: Int, val category: String, val target: String)

object LucentCore {
    init {
        System.loadLibrary("lucent_jni")
    }

    @JvmStatic external fun nativeInitDb(dbPath: String): Boolean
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

    @JvmStatic external fun nativeListTasks(): String
    @JvmStatic external fun nativeUpsertTask(
        id: String, startTime: String, durMin: Int, title: String, tiny: String,
        launch: String, strictness: Int, bucket: Int, seed: String, timbre: Int
    ): Boolean
    @JvmStatic external fun nativeDeleteTask(id: String): Boolean
    @JvmStatic external fun nativeCompleteTask(id: String, completed: Boolean): Boolean
    @JvmStatic external fun nativeParkOpenWorkTasks(): Boolean

    @JvmStatic external fun nativeListShelves(): String
    @JvmStatic external fun nativeUpsertShelf(
        id: String, kind: Int, title: String, estMin: Int, energy: String,
        progress: String, launch: String, tiny: String
    ): Boolean
    @JvmStatic external fun nativeDeleteShelf(id: String): Boolean
    @JvmStatic external fun nativeAdvanceShelf(id: String): String
    @JvmStatic external fun nativeListHabits(): String

    @JvmStatic external fun nativeNextAlarm(): String
    @JvmStatic external fun nativeFireAnchor(triggerType: Int, ignoreCooldown: Boolean): String

    @JvmStatic external fun nativeStartTask(id: String, tiny5m: Boolean): Boolean
    @JvmStatic external fun nativeStartAdHoc(title: String, tiny: String, launch: String, bucket: Int, durMin: Int, tiny5m: Boolean)
    @JvmStatic external fun nativeTickSession(dtSec: Int): Boolean
    @JvmStatic external fun nativeExtendSession(mins: Int)
    @JvmStatic external fun nativeTogglePause()
    @JvmStatic external fun nativeCompleteActive()
    @JvmStatic external fun nativeGetSession(): String
    @JvmStatic external fun nativeBuildSightlineCue(): String

    @JvmStatic external fun nativeLoadSettings(): String
    @JvmStatic external fun nativeSaveSettings(
        testingMode: Boolean, sightline: Boolean, offDuty: Boolean,
        seed: String, timbre: Int, minHz: Float, maxHz: Float, stepSec: Float,
        notes: Int, attack: Float, release: Float, warmthHz: Float
    )

    @JvmStatic external fun nativeListServiceGroups(): String
    @JvmStatic external fun nativeUpsertServiceGroup(id: String, name: String, links: String, limitMin: Int): Boolean
    @JvmStatic external fun nativeDeleteServiceGroup(id: String): Boolean
    @JvmStatic external fun nativeAddUsageMinutes(serviceId: String, mins: Int): Boolean
    @JvmStatic external fun nativeGetTelemetrySummary(): String

    @JvmStatic external fun nativeEvaluateGuard(target: String): String
    @JvmStatic external fun nativeListCache(): String
    @JvmStatic external fun nativeExportCoachMarkdown(): String

    @Volatile
    private var dbInitialized = false

    val tuning = PadTuning()
    var testingMode = false
    var sightlineEnabled = true
    var offDutyMode = false
    var suggestionIndex = 0
    var suggestionHidden = false

    val tasks = mutableListOf<TaskItem>()
    val shelfItems = mutableListOf<ShelfItem>()
    val quotas = mutableListOf<QuotaService>()

    fun ensureInit(ctx: Context) {
        if (!dbInitialized) {
            synchronized(this) {
                if (!dbInitialized) {
                    val dbFile = File(ctx.applicationContext.filesDir, "lucent.db")
                    nativeInitDb(dbFile.absolutePath)
                    dbInitialized = true
                    loadSettingsFromDb()
                    reloadAll()
                }
            }
        }
    }

    private fun strictFromInt(v: Int): String = when (v) {
        1 -> "Gentle"
        2 -> "Focused"
        3 -> "Lockdown"
        4 -> "Rest"
        else -> "Focused"
    }

    fun strictToInt(s: String): Int = when (s) {
        "Gentle" -> 1
        "Lockdown" -> 3
        "Rest" -> 4
        else -> 2
    }

    private fun bucketFromInt(v: Int): String = when (v) {
        0 -> "Work"
        1 -> "Hobby"
        2 -> "Fun"
        else -> "Rest"
    }

    fun bucketToInt(b: String): Int = when (b) {
        "Hobby" -> 1
        "Fun" -> 2
        "Rest" -> 3
        else -> 0
    }

    fun loadSettingsFromDb() {
        val parts = nativeLoadSettings().split("|")
        if (parts.size >= 12) {
            testingMode = parts[0] == "1"
            sightlineEnabled = parts[1] == "1"
            offDutyMode = parts[2] == "1"
            val d = PadTuning.DEFAULT
            tuning.seed = parts[3].ifEmpty { d.seed }
            tuning.timbre = parts[4].toIntOrNull() ?: d.timbre
            tuning.minHz = parts[5].toFloatOrNull() ?: d.minHz
            tuning.maxHz = parts[6].toFloatOrNull() ?: d.maxHz
            tuning.stepSec = parts[7].toFloatOrNull() ?: d.stepSec
            tuning.noteCount = parts[8].toIntOrNull() ?: d.noteCount
            tuning.attackSec = parts[9].toFloatOrNull() ?: d.attackSec
            tuning.releaseSec = parts[10].toFloatOrNull() ?: d.releaseSec
            tuning.warmthHz = parts[11].toFloatOrNull() ?: d.warmthHz
        }
    }

    fun saveSettingsToDb() {
        nativeSaveSettings(
            testingMode, sightlineEnabled, offDutyMode,
            tuning.seed, tuning.timbre, tuning.minHz, tuning.maxHz, tuning.stepSec,
            tuning.noteCount, tuning.attackSec, tuning.releaseSec, tuning.warmthHz
        )
    }

    fun reloadAll() {
        tasks.clear()
        nativeListTasks().lines().filter { it.isNotBlank() }.forEach { line ->
            val p = line.split("|")
            if (p.size >= 14) {
                tasks.add(
                    TaskItem(
                        id = p[0],
                        startTime = p[1],
                        endTime = p[2],
                        durationMinutes = p[3].toIntOrNull() ?: 30,
                        title = p[4],
                        tinyAction = p[5],
                        launchTarget = p[6],
                        strictness = strictFromInt(p[7].toIntOrNull() ?: 2),
                        bucket = bucketFromInt(p[8].toIntOrNull() ?: 0),
                        seed = p[9],
                        timbre = p[10].toIntOrNull() ?: 0,
                        completed = p[11] == "1",
                        active = p[12] == "1",
                        status = p[13]
                    )
                )
            }
        }

        shelfItems.clear()
        nativeListShelves().lines().filter { it.isNotBlank() }.forEach { line ->
            val p = line.split("|")
            if (p.size >= 8) {
                shelfItems.add(
                    ShelfItem(
                        id = p[0],
                        kind = p[1].toIntOrNull() ?: 0,
                        title = p[2],
                        estMinutes = p[3].toIntOrNull() ?: 25,
                        energy = p[4],
                        progress = p[5],
                        launchTarget = p[6],
                        tinyAction = p[7]
                    )
                )
            }
        }

        quotas.clear()
        nativeListServiceGroups().lines().filter { it.isNotBlank() }.forEach { line ->
            val p = line.split("|")
            if (p.size >= 6) {
                quotas.add(
                    QuotaService(
                        id = p[0],
                        name = p[1],
                        links = p[2],
                        usedMin = p[3].toIntOrNull() ?: 0,
                        limitMin = p[4].toIntOrNull() ?: 15,
                        onTaskExempt = p[5] == "1"
                    )
                )
            }
        }
    }

    fun activeTask(): TaskItem =
        tasks.firstOrNull { it.active } ?: tasks.firstOrNull { !it.completed } ?: TaskItem(
            "fallback", "16:30", "17:30", 60, "Focus Block", "Start 5m", "", "Focused", "Work", tuning.seed, tuning.timbre
        )

    fun sessionState(): SessionState {
        val p = nativeGetSession().split("|")
        if (p.size < 12) return SessionState()
        return SessionState(
            active = p[0] == "1",
            running = p[1] == "1",
            tinyMode = p[2] == "1",
            softEnded = p[3] == "1",
            taskId = p[4],
            title = p[5],
            tinyAction = p[6],
            launchTarget = p[7],
            bucket = bucketFromInt(p[8].toIntOrNull() ?: 0),
            strictness = strictFromInt(p[9].toIntOrNull() ?: 2),
            remainingSec = p[10].toIntOrNull() ?: 0,
            totalSec = p[11].toIntOrNull() ?: 0
        )
    }

    fun startTask(id: String, tiny5m: Boolean): Boolean {
        val ok = nativeStartTask(id, tiny5m)
        if (ok) {
            offDutyMode = false
            reloadAll()
        }
        return ok
    }

    fun startAdHoc(title: String, tiny: String, launch: String, bucket: Int, durMin: Int, tiny5m: Boolean) {
        nativeStartAdHoc(title, tiny, launch, bucket, durMin, tiny5m)
    }

    fun nextAlarm(): ReminderData? = parseReminder(nativeNextAlarm())

    fun fireAnchor(triggerType: Int, ignoreCooldown: Boolean): ReminderData? =
        parseReminder(nativeFireAnchor(triggerType, ignoreCooldown))

    private fun parseReminder(raw: String): ReminderData? {
        if (raw.isBlank()) return null
        val p = raw.split("|")
        if (p.size < 13) return null
        return ReminderData(
            id = p[0],
            sourceId = p[1],
            isHabit = p[2] == "1",
            title = p[3],
            tinyAction = p[4],
            launchTarget = p[5],
            strictness = strictFromInt(p[6].toIntOrNull() ?: 1),
            bucket = bucketFromInt(p[7].toIntOrNull() ?: 0),
            durationMinutes = p[8].toIntOrNull() ?: 25,
            seed = p[9],
            timbre = p[10].toIntOrNull() ?: 0,
            reason = p[11],
            fireEpochSec = p[12].toLongOrNull() ?: 0L
        )
    }

    fun buildSightlineCue(): String = nativeBuildSightlineCue()

    fun resetTuning() {
        tuning.resetTuning()
        saveSettingsToDb()
    }

    fun randomizeActiveSeed(): String {
        val s = nativeRandomSeed()
        tuning.seed = s
        saveSettingsToDb()
        return s
    }

    fun computeMotif(cfg: PadTuning = tuning): FloatArray =
        nativeComputeMotifNorms(cfg.seed, cfg.timbre, cfg.minHz, cfg.maxHz, cfg.stepSec, cfg.noteCount, cfg.attackSec, cfg.releaseSec, cfg.warmthHz)

    fun evaluateGuard(target: String): GuardResult {
        val parts = nativeEvaluateGuard(target).split("|")
        return GuardResult(
            allowed = parts.getOrNull(0) == "ALLOW",
            source = parts.getOrNull(1) ?: "cache",
            confidencePct = parts.getOrNull(2)?.toIntOrNull() ?: 95,
            category = parts.getOrNull(3) ?: "study_research",
            target = parts.getOrNull(4) ?: target
        )
    }
}
