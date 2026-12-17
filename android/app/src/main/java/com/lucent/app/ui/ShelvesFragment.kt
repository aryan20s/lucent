package com.lucent.app.ui

import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.lucent.app.LucentCore
import com.lucent.app.R
import com.lucent.app.alarm.ExactAlarmScheduler
import com.lucent.app.alarm.IntentLauncher

/**
 * Personal Shelves page backed by SQLite WAL: Pending Tasks, To-Watch, To-Play, Hobbies
 * with Add/Delete, persistent Ep +1 auto-advance, Just 5m, and real 1-Click Auto-Launch.
 */
class ShelvesFragment(private val ctx: Context) {
    private var tab = 0

    fun createView(parent: ViewGroup): View {
        val dp = ctx.resources.displayMetrics.density
        val scroll = ScrollView(ctx).apply { overScrollMode = View.OVER_SCROLL_NEVER }
        val root = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (16 * dp).toInt())
        }
        scroll.addView(root)

        val tabsRow = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL }

        // Quick Add Row persisted to SQLite
        val addBox = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundResource(R.drawable.bg_card)
            setPadding((12 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt())
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (10 * dp).toInt() }
        }
        val titleEt = EditText(ctx).apply {
            hint = "Item title"
            setHintTextColor(ctx.getColor(R.color.text_muted))
            setTextColor(ctx.getColor(R.color.text_primary))
            textSize = 13f
            setBackgroundResource(R.drawable.bg_well)
            setPadding((10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt())
        }
        val targetRow = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (6 * dp).toInt() }
        }
        val targetEt = EditText(ctx).apply {
            hint = "Web link or app package (optional)"
            setHintTextColor(ctx.getColor(R.color.text_muted))
            setTextColor(ctx.getColor(R.color.text_primary))
            textSize = 12.5f
            setBackgroundResource(R.drawable.bg_well)
            setPadding((10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt())
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }
        val addBtn = TextView(ctx).apply {
            text = "Add Item"; textSize = 12.5f; gravity = Gravity.CENTER
            setTextColor(ctx.getColor(R.color.text_primary)); setBackgroundResource(R.drawable.btn_jewel)
            setPadding((14 * dp).toInt(), (8 * dp).toInt(), (14 * dp).toInt(), (8 * dp).toInt())
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() }
        }
        targetRow.addView(targetEt)
        targetRow.addView(addBtn)
        addBox.addView(titleEt)
        addBox.addView(targetRow)

        val listSlot = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (10 * dp).toInt() }
        }
        root.addView(tabsRow)
        root.addView(addBox)
        root.addView(listSlot)

        val names = arrayOf("Pending", "To-Watch", "To-Play", "Hobbies")
        val tabViews = mutableListOf<TextView>()

        fun renderItems() {
            tabViews.forEachIndexed { i, tv -> tv.setBackgroundResource(if (i == tab) R.drawable.btn_jewel else R.drawable.btn_glass) }
            listSlot.removeAllViews()
            val items = LucentCore.shelfItems.filter { it.kind == tab }
            if (items.isEmpty()) {
                val emptyCard = LinearLayout(ctx).apply {
                    orientation = LinearLayout.VERTICAL
                    gravity = Gravity.CENTER
                    setBackgroundResource(R.drawable.bg_card)
                    setPadding((16 * dp).toInt(), (24 * dp).toInt(), (16 * dp).toInt(), (24 * dp).toInt())
                }
                emptyCard.addView(TextView(ctx).apply {
                    text = "No items in ${names[tab]}"
                    textSize = 13.5f
                    gravity = Gravity.CENTER
                    setTextColor(ctx.getColor(R.color.text_primary))
                })
                emptyCard.addView(TextView(ctx).apply {
                    text = "Save items above for free-time suggestions."
                    textSize = 12f
                    gravity = Gravity.CENTER
                    setTextColor(ctx.getColor(R.color.text_muted))
                    setPadding(0, (4 * dp).toInt(), 0, 0)
                })
                listSlot.addView(emptyCard)
                return
            }
            items.forEach { item ->
                val card = LinearLayout(ctx).apply {
                    orientation = LinearLayout.VERTICAL
                    setBackgroundResource(R.drawable.bg_card)
                    setPadding((14 * dp).toInt(), (12 * dp).toInt(), (14 * dp).toInt(), (12 * dp).toInt())
                    layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = (10 * dp).toInt() }
                }
                val head = LinearLayout(ctx).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER_VERTICAL
                }
                head.addView(TextView(ctx).apply {
                    text = item.title
                    textSize = 15f
                    paint.isFakeBoldText = true
                    setTextColor(ctx.getColor(R.color.text_primary))
                    layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                })
                if (item.progress.isNotEmpty()) {
                    head.addView(TextView(ctx).apply {
                        text = item.progress
                        textSize = 11.5f
                        setTextColor(ctx.getColor(R.color.accent_cyan))
                        setBackgroundResource(R.drawable.btn_glass)
                        setPadding((8 * dp).toInt(), (2 * dp).toInt(), (8 * dp).toInt(), (2 * dp).toInt())
                    })
                }
                card.addView(head)
                card.addView(TextView(ctx).apply {
                    text = "${item.estMinutes} min   ${item.tinyAction}"
                    textSize = 12f
                    setTextColor(ctx.getColor(R.color.text_muted))
                    setPadding(0, (3 * dp).toInt(), 0, 0)
                })

                val row = LinearLayout(ctx).apply {
                    orientation = LinearLayout.HORIZONTAL
                    layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (10 * dp).toInt() }
                }
                fun abtn(l: String, textCol: Int = R.color.text_primary, fn: () -> Unit) = TextView(ctx).apply {
                    text = l; textSize = 12f; gravity = Gravity.CENTER
                    setTextColor(ctx.getColor(textCol)); setBackgroundResource(R.drawable.btn_glass)
                    setPadding((10 * dp).toInt(), (7 * dp).toInt(), (10 * dp).toInt(), (7 * dp).toInt())
                    setOnClickListener { fn() }
                }
                row.addView(abtn("Open") {
                    if (item.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, item.launchTarget)
                    else Toast.makeText(ctx, "No link or app configured for this item.", Toast.LENGTH_SHORT).show()
                }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
                row.addView(abtn("5 min") {
                    LucentCore.startAdHoc(item.title, item.tinyAction, item.launchTarget, if (item.kind == 0) 0 else 2, 5, true)
                    if (item.launchTarget.isNotEmpty()) IntentLauncher.launch(ctx, item.launchTarget)
                    ExactAlarmScheduler.updateSightlineNotification(ctx)
                }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                if (item.kind == 1 || item.progress.isNotEmpty()) {
                    row.addView(abtn("+1") {
                        LucentCore.nativeAdvanceShelf(item.id)
                        LucentCore.reloadAll()
                        renderItems()
                    }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                }
                row.addView(abtn("×", R.color.accent_pink) {
                    LucentCore.nativeDeleteShelf(item.id)
                    LucentCore.reloadAll()
                    renderItems()
                }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() })
                card.addView(row)
                listSlot.addView(card)
            }
        }

        addBtn.setOnClickListener {
            val t = titleEt.text.toString().trim()
            if (t.isEmpty()) {
                Toast.makeText(ctx, "Enter a title first", Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            val tgt = targetEt.text.toString().trim()
            LucentCore.nativeUpsertShelf(
                "", tab, t, if (tab == 1) 24 else 25,
                if (tab == 1) "Low" else "Med",
                if (tab == 1) "Ep 1" else "",
                tgt, "Start for 5 minutes"
            )
            LucentCore.reloadAll()
            titleEt.setText("")
            targetEt.setText("")
            renderItems()
        }

        names.forEachIndexed { idx, name ->
            val tv = TextView(ctx).apply {
                text = name; textSize = 12f; gravity = Gravity.CENTER
                setTextColor(ctx.getColor(R.color.text_primary))
                setBackgroundResource(if (idx == tab) R.drawable.btn_jewel else R.drawable.btn_glass)
                setPadding(0, (8 * dp).toInt(), 0, (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { if (idx > 0) marginStart = (6 * dp).toInt() }
                setOnClickListener { tab = idx; renderItems() }
            }
            tabViews.add(tv)
            tabsRow.addView(tv)
        }

        renderItems()
        return scroll
    }
}
