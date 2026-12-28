package com.lucent.app.ui

import android.content.Context
import android.text.Editable
import android.text.TextWatcher
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.LinearLayout
import com.lucent.app.LucentCore
import com.lucent.app.R
import org.json.JSONObject

/** Adding something to do: a title ("Finish lab report by Friday"), then its first 5-minute step. */
class CaptureView(ctx: Context, private val added: (String) -> Unit) {
    companion object {
        // What is half typed outlives a redraw of the page
        private var draftTitle = ""
        private var draftStep = ""
    }

    val view: LinearLayout = Ui.vbox(ctx)
    private val title = LabeledField(ctx, "Add something to do, with “by Friday” if it is due", "Finish lab report by Friday", draftTitle)
    private val step = LabeledField(ctx, "First 5-minute step", "Open the document and write the title", draftStep)
    private val due = Ui.text(ctx, "", TextType.Small, R.color.accent_amber).apply { setPadding(ctx.px(2), 0, 0, ctx.px(8)) }
    private val more = Ui.vbox(ctx)

    init {
        view.addView(title.view)
        more.addView(due)
        more.addView(step.view)
        more.addView(Ui.button(ctx, "Add", Btn.Primary, ButtonSize.Regular) { add() })
        view.addView(more, Ui.lp(ViewGroup.LayoutParams.MATCH_PARENT))
        val w = object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) = sync()
        }
        title.edit.addTextChangedListener(w)
        step.edit.addTextChangedListener(w)
        step.edit.imeOptions = EditorInfo.IME_ACTION_DONE
        step.edit.setOnEditorActionListener { _, id, _ -> if (id == EditorInfo.IME_ACTION_DONE) { add(); true } else false }
        sync()
    }

    private fun sync() {
        draftTitle = title.edit.text.toString()
        draftStep = step.edit.text.toString()
        more.visibility = if (title.value.isEmpty()) View.GONE else View.VISIBLE
        val label = if (title.value.isEmpty()) "" else JSONObject(LucentCore.nQuickEntry(title.value)).optString("label")
        due.text = label
        due.visibility = if (label.isEmpty()) View.GONE else View.VISIBLE
    }

    private fun add() {
        if (title.value.isEmpty()) return
        if (step.value.isEmpty()) {
            step.error("Write the first 5-minute step.")
            step.edit.requestFocus()
            return
        }
        val id = LucentCore.nTodoAdd(title.value, step.value)
        if (id.isEmpty()) {
            step.error("Could not save. Try again.")
            return
        }
        step.error(null)
        title.edit.setText("")
        step.edit.setText("")
        added(id)
    }
}
