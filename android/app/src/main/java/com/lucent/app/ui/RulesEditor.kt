package com.lucent.app.ui

import android.os.Build
import android.os.SystemClock
import android.text.Editable
import android.text.InputType
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ListPopupWindow
import android.widget.PopupMenu
import android.widget.TextView
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.MatchAll
import com.lucent.app.MatchRules
import com.lucent.app.R
import com.lucent.app.RecentApp

/**
 * The match-rules editor of the rule and block dialogs, as on the desktop: one section per
 * kind of rule, each with a match field and an "except" field. App fields are typed in like any other;
 * they also suggest recent apps, narrowed by what is being typed.
 */
class RulesEditor(private val host: MainActivity, initial: MatchRules, private val mode: Mode) {
    enum class Mode { Rule, Whitelist }

    private class Kind(val key: String, val label: String, val allowedLabel: String, val menu: String, val hint: String)

    private class Section(val view: LinearLayout, val match: LabeledField, val except: LabeledField)

    /** A combination: its fields by the place of their kind in KINDS. */
    private class Combo(val view: LinearLayout, val fields: List<LabeledField>, val problem: TextView)

    private companion object {
        val KINDS = listOf(
            Kind("exe", "Windows apps", "Allowed Windows apps", "Windows Apps", "WhatsApp.Root.exe, Discord.exe"),
            Kind("title", "Window titles", "Allowed window titles", "Window Titles", "Regex, such as WhatsApp"),
            Kind("url", "Website URLs", "Allowed website URLs", "Website URLs", "Regex, such as ^https://web\\.whatsapp\\.com/"),
            Kind("package", "Android packages", "Allowed Android packages", "Android Packages", "Regex, such as ^com\\.whatsapp$")
        )
        const val EXE = 0
        const val TITLE = 1
        const val URL = 2
        const val PACKAGE = 3
        const val COMBO = 100
        const val INPUT = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
        val PLAIN = Regex("^[\\w. ]*$")
    }

    val view: LinearLayout = Ui.vbox(host)
    private val recent: List<RecentApp> by lazy { LucentCore.recentApps() }
    private val sections: List<Section>
    private val combos = ArrayList<Combo>()
    private val comboBox = Ui.vbox(host)
    private val emptyLabel = label("Allowed apps and sites")
    private val addRule = Ui.button(host, "Add Match ▾") {}
    private val problem = Ui.text(host, "", TextType.Small, R.color.accent_pink)
    private val preview = Ui.vbox(host)
    private var attempted = false
    private val suggestions = ArrayList<AppSuggestions>()
    private val refreshLater = Runnable { refresh() }

    init {
        val values = initial.fields()
        sections = KINDS.indices.map { k -> section(k, values[k * 2], values[k * 2 + 1]) }
        initial.all.take(MatchAll.MAX).forEach { addCombo(it) }
        // Nothing yet: start with this phone's own kind of app
        if (combos.isEmpty() && sections.none { it.view.visibility == View.VISIBLE }) sections[PACKAGE].view.visibility = View.VISIBLE
        sections.forEach { view.addView(it.view) }
        view.addView(comboBox)
        view.addView(emptyLabel)
        addRule.setOnClickListener { showMenu(it) }
        view.addView(Ui.buttonRow(host, listOf(addRule)).apply { layoutParams = Ui.lp().apply { bottomMargin = host.px(12) } })
        view.addView(problem.apply { layoutParams = Ui.lp().apply { bottomMargin = host.px(12) } })
        view.addView(preview.apply { layoutParams = Ui.lp().apply { bottomMargin = host.px(12) } })
        refresh()
    }

    /** The fields shown; a removed section keeps nothing. */
    fun rules(): MatchRules = MatchRules.of(sections.flatMap { s ->
        if (s.view.visibility == View.VISIBLE) listOf(s.match.value, s.except.value) else listOf("", "")
    }, combos.map { c -> MatchAll(c.fields[EXE].value, c.fields[TITLE].value, c.fields[URL].value, c.fields[PACKAGE].value) })

    /** Shows what is wrong and returns the field to fix, or null when the rules can be saved. */
    fun validate(): EditText? {
        attempted = true
        view.removeCallbacks(refreshLater)
        return refresh()
    }

    /** Closes an open list of recent apps, so that Back leaves the dialog alone. */
    fun closeSuggestions(): Boolean = suggestions.any { it.close() }

    private fun label(s: String) =
        Ui.text(host, s, TextType.Small, R.color.text_secondary).apply { setPadding(host.px(2), 0, 0, host.px(6)) }

    private fun section(k: Int, match: String, except: String): Section {
        val kind = KINDS[k]
        val name = if (mode == Mode.Whitelist) kind.allowedLabel else kind.label
        val box = Ui.vbox(host)
        val matchF = field(k, kind.hint, match)
        val exceptF = field(k, "None", except)
        matchF.edit.contentDescription = name
        exceptF.edit.contentDescription = "$name, except"
        matchF.view.layoutParams = Ui.lp().apply { bottomMargin = host.px(6) }

        val head = Ui.hbox(host)
        head.addView(label(name), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(Ui.button(host, "×", Btn.Flat, ButtonSize.Icon) {
            box.visibility = View.GONE
            matchF.edit.setText("")
            exceptF.edit.setText("")
            refresh()
        }.apply { contentDescription = "Remove ${kind.label.lowercase()}" })
        box.addView(head)
        box.addView(matchF.view)

        val row = Ui.hbox(host).apply { gravity = Gravity.TOP }
        row.addView(Ui.text(host, "except", TextType.Small, R.color.text_muted).apply {
            gravity = Gravity.CENTER_VERTICAL
            minHeight = host.px(44)
            setPadding(host.px(12), 0, 0, 0)
        }, Ui.lp(host.px(68)))
        row.addView(exceptF.view, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        box.addView(row, Ui.lp().apply { bottomMargin = host.px(12) })
        box.visibility = if (match.isNotEmpty() || except.isNotEmpty()) View.VISIBLE else View.GONE
        return Section(box, matchF, exceptF)
    }

    /** App, title and URL, all of which must match. A Windows app shows only in one that came from the computer. */
    private fun addCombo(c: MatchAll): Combo {
        val box = Ui.vbox(host)
        val name = if (mode == Mode.Whitelist) "Allowed combination" else "Combination"
        val fields = listOf(c.exe, c.title, c.url, c.pkg).mapIndexed { k, v -> field(k, "Any", v) }
        val problem = Ui.text(host, "", TextType.Small, R.color.accent_pink).apply { setPadding(0, 0, 0, host.px(8)) }
        val combo = Combo(box, fields, problem)
        val head = Ui.hbox(host)
        head.addView(label("$name: all of these must match"), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(Ui.button(host, "×", Btn.Flat, ButtonSize.Icon) {
            combos.remove(combo)
            comboBox.removeView(box)
            refresh()
        }.apply { contentDescription = "Remove combination" })
        box.addView(head)
        for ((k, word) in listOf(PACKAGE to "app", TITLE to "title", URL to "URL", EXE to "exe")) {
            if (k == EXE && c.exe.isEmpty()) continue
            fields[k].edit.contentDescription = "$name, ${KINDS[k].label.lowercase()}"
            fields[k].view.layoutParams = Ui.lp().apply { bottomMargin = host.px(6) }
            val row = Ui.hbox(host).apply { gravity = Gravity.TOP }
            row.addView(Ui.text(host, word, TextType.Small, R.color.text_muted).apply {
                gravity = Gravity.CENTER_VERTICAL
                minHeight = host.px(44)
                setPadding(host.px(12), 0, 0, 0)
            }, Ui.lp(host.px(56)))
            row.addView(fields[k].view, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            box.addView(row, Ui.lp())
        }
        box.addView(problem)
        combos.add(combo)
        comboBox.addView(box, Ui.lp().apply { bottomMargin = host.px(12) })
        return combo
    }

    private fun field(k: Int, hint: String, value: String): LabeledField {
        val apps = when (k) {
            EXE -> recent.filter { it.isExe }
            PACKAGE -> recent.filter { !it.isExe }
            else -> emptyList()
        }
        val chevron = if (apps.isEmpty()) null
            else Ui.button(host, "▾", Btn.Flat, ButtonSize.Icon) {}.apply { contentDescription = "Recent apps" }
        val f = LabeledField(host, null, hint, value, INPUT, trailing = chevron, wraps = true)
        val suggest = chevron?.let { AppSuggestions(f.edit, apps) }?.also { suggestions.add(it) }
        chevron?.setOnClickListener { suggest?.toggle() }
        f.edit.setOnFocusChangeListener { _, focused -> if (!focused) suggest?.close() }
        f.edit.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) {
                if (f.edit.hasFocus()) suggest?.typed()
                view.removeCallbacks(refreshLater)
                view.postDelayed(refreshLater, 250)
            }
        })
        return f
    }

    private fun showMenu(anchor: View) {
        val m = PopupMenu(host, anchor)
        KINDS.forEachIndexed { i, kind -> if (sections[i].view.visibility != View.VISIBLE) m.menu.add(0, i, i, kind.menu) }
        if (combos.size < MatchAll.MAX) m.menu.add(1, COMBO, KINDS.size, "Combination")
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) m.menu.setGroupDividerEnabled(true)
        m.setOnMenuItemClickListener {
            if (it.itemId == COMBO) {
                addCombo(MatchAll()).fields[PACKAGE].edit.requestFocus()
                refresh()
                return@setOnMenuItemClickListener true
            }
            sections[it.itemId].view.visibility = View.VISIBLE
            sections[it.itemId].match.edit.requestFocus()
            refresh()
            true
        }
        m.show()
    }

    /** Checks the rules as the core matches them; returns the field with the problem, if any. */
    private fun refresh(): EditText? {
        val shown = sections.filter { it.view.visibility == View.VISIBLE }
        addRule.visibility = if (shown.size < sections.size || combos.size < MatchAll.MAX) View.VISIBLE else View.GONE
        emptyLabel.visibility = if (mode == Mode.Whitelist && shown.isEmpty() && combos.isEmpty()) View.VISIBLE else View.GONE

        val r = rules()
        val c = LucentCore.checkRules(r, whitelist = mode == Mode.Whitelist, preview = mode == Mode.Rule)
        // An untouched dialog is not told off; a field's problem is told under that field
        // Nor is an app name still being typed, while the list offers to complete it
        val told = c.problem.isNotEmpty() && (attempted || !r.isEmpty) && suggestions.none { it.completing }
        val at = KINDS.indexOfFirst { it.key == c.problemField }
        // The core leaves empty combinations out: back to the one on the screen
        val combo = if (c.problemSet < 0) null else combos.filterNot { x -> x.fields.all { it.value.isEmpty() } }.getOrNull(c.problemSet)
        problem.text = c.problem
        problem.visibility = if (told && at < 0) View.VISIBLE else View.GONE
        sections.forEachIndexed { i, s ->
            s.match.error(if (told && combo == null && i == at && !c.problemInExclude) c.problem else null)
            s.except.error(if (told && combo == null && i == at && c.problemInExclude) c.problem else null)
        }
        combos.forEach { x ->
            // One still being filled in is not told off
            val tell = told && x === combo && (attempted || x.fields.none { it.edit.hasFocus() })
            x.problem.text = if (tell) c.problem else ""
            x.problem.visibility = if (tell) View.VISIBLE else View.GONE
        }

        preview.removeAllViews()
        preview.visibility = if (mode == Mode.Rule && c.problem.isEmpty()) View.VISIBLE else View.GONE
        if (preview.visibility == View.VISIBLE) {
            part("Last 7 days", c.totalSec, c.rows)
            if (c.excludedSec > 0) part("Excluded", c.excludedSec, c.excludedRows)
        }
        return when {
            c.problem.isEmpty() -> null
            combo != null -> combo.fields[if (at == EXE && combo.fields[EXE].value.isEmpty()) PACKAGE else maxOf(at, 0)].edit
            at >= 0 -> if (c.problemInExclude) sections[at].except.edit else sections[at].match.edit
            else -> (shown.firstOrNull() ?: sections[PACKAGE]).match.edit
        }
    }

    private fun part(title: String, sec: Long, rows: List<Pair<String, Long>>) {
        fun line(left: String, right: String, color: Int) = Ui.hbox(host).apply {
            addView(Ui.line(host, left, TextType.Small, color), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            addView(Ui.gapStart(Ui.text(host, right, TextType.Small, R.color.text_muted), host, 8))
        }
        preview.addView(line(title, if (sec > 0) Ui.hm(sec) else "", R.color.text_secondary).apply {
            if (preview.childCount > 0) setPadding(0, host.px(6), 0, 0)
        })
        if (rows.isEmpty()) preview.addView(Ui.text(host, "Nothing matched.", TextType.Small, R.color.text_muted))
        rows.forEach { (text, s) -> preview.addView(line(text, Ui.hm(s), R.color.text_primary)) }
    }

    /** Recent apps under an app field. The keyboard stays up and the field stays typed in. */
    private inner class AppSuggestions(private val edit: EditText, private val apps: List<RecentApp>) {
        private var typing = false
        private var picking = false
        private var closedAt = 0L
        private var items: List<RecentApp> = apps
        private val adapter = object : BaseAdapter() {
            override fun getCount() = items.size
            override fun getItem(i: Int) = items[i]
            override fun getItemId(i: Int) = i.toLong()
            override fun getView(i: Int, convert: View?, parent: ViewGroup?): View {
                val a = items[i]
                return Ui.hbox(host).apply {
                    minimumHeight = host.px(48)
                    setPadding(host.px(12), host.px(4), host.px(12), host.px(4))
                    addView(Ui.text(host, if (listed(a.app)) "✓" else "", TextType.Small, R.color.accent_mint), Ui.lp(host.px(22)))
                    val name = AppNames.label(host, a.app)
                    val texts = Ui.vbox(host)
                    texts.addView(Ui.line(host, name, TextType.Small))
                    if (name != a.app) texts.addView(Ui.line(host, a.app, TextType.Small, R.color.text_muted))
                    addView(texts, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
                    addView(Ui.gapStart(Ui.text(host, Ui.hm(a.seconds), TextType.Small, R.color.text_muted), host, 8))
                }
            }
        }
        private val popup = ListPopupWindow(host).apply {
            anchorView = edit
            isModal = false
            inputMethodMode = ListPopupWindow.INPUT_METHOD_NEEDED
            setBackgroundDrawable(Ui.round(host, 0xFF14233C.toInt(), 0x57BAE0FF))
            setAdapter(adapter)
            setOnDismissListener {
                closedAt = SystemClock.uptimeMillis()
                if (typing) view.post(refreshLater)
            }
            setOnItemClickListener { _, _, i, _ -> pick(items[i].app) }
        }

        /** Whether the list is offering to complete an entry being typed. */
        val completing: Boolean get() = typing && popup.isShowing

        private fun text() = edit.text.toString()
        private fun separator() = if (apps.first().isExe) ',' else '|'
        /** What is being typed: the text after the last separator. */
        private fun entry() = text().substringAfterLast(separator()).trim()
        /** The text without the entry being typed. */
        private fun finished() = (if (typing) text().substringBeforeLast(separator(), "") else text()).trim()
        private fun listed(app: String) = finished().let { it.isNotEmpty() && LucentCore.nAddApp(it, app) == it }

        fun toggle() {
            // The touch on the arrow has already closed an open list, as a touch outside it
            val justClosed = SystemClock.uptimeMillis() - closedAt < 400
            edit.requestFocus()
            if (popup.isShowing) popup.dismiss() else if (!justClosed) show(false)
        }

        fun close(): Boolean {
            if (!popup.isShowing) return false
            popup.dismiss()
            return true
        }

        fun typed() {
            if (!picking) show(true)
        }

        private fun show(whileTyping: Boolean) {
            typing = whileTyping
            val typed = if (whileTyping) entry() else ""
            // Inside a regex there is nothing to suggest; a plain word finds apps by name or package
            val plain = PLAIN.matches(typed) && text().count { it == '(' } == text().count { it == ')' }
            items = when {
                typed.isEmpty() -> if (whileTyping && text().isNotBlank()) emptyList() else apps
                !plain || apps.any { it.app == typed && it.isExe } -> emptyList()
                else -> apps.filter { it.app.contains(typed, true) || AppNames.label(host, it.app).contains(typed, true) }
            }
            if (items.isEmpty()) { popup.dismiss(); return }
            adapter.notifyDataSetChanged()
            popup.height = if (items.size > 5) host.px(48 * 5 + 24) else ViewGroup.LayoutParams.WRAP_CONTENT
            if (edit.isAttachedToWindow) popup.show()
        }

        /** Completes the entry being typed; from the open list, adds the app or takes a ticked one out. */
        private fun pick(app: String) {
            val sep = separator()
            val base = finished()
            val exact = LucentCore.nAddApp("", app)
            val parts = base.split(sep).map { it.trim() }.filter { it.isNotEmpty() }
            val next = if (!typing && exact in parts) parts.filter { it != exact }.joinToString(if (sep == ',') ", " else "|")
                else LucentCore.nAddApp(base, app)
            picking = true
            edit.setText(next)
            edit.setSelection(edit.text.length)
            picking = false
            if (typing) popup.dismiss() else adapter.notifyDataSetChanged()
        }
    }
}
