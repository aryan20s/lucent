package com.lucent.app.ui

import android.content.Context
import android.graphics.Typeface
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

/**
 * Daily Service Quotas (backed by local SQLite store) + Contextual Rule Tester.
 */
class GuardFragment(private val ctx: Context) {
    private var lastVerdictText: String = ""
    private var lastVerdictAllowed: Boolean = true

    fun createView(parent: ViewGroup): View {
        val dp = ctx.resources.displayMetrics.density
        val scroll = ScrollView(ctx).apply { overScrollMode = View.OVER_SCROLL_NEVER }
        val root = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (16 * dp).toInt())
        }
        scroll.addView(root)

        fun rebuild() {
            root.removeAllViews()

            // 1. Daily Service Quotas Card
            val qCard = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundResource(R.drawable.bg_card)
                setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt())
            }
            qCard.addView(TextView(ctx).apply {
                text = "Daily Service Quotas"; textSize = 15f; setTextColor(ctx.getColor(R.color.text_primary))
            })
            qCard.addView(TextView(ctx).apply {
                text = "Resets daily at 04:00"; textSize = 12f; setTextColor(ctx.getColor(R.color.text_muted))
            })

            if (LucentCore.quotas.isEmpty()) {
                qCard.addView(TextView(ctx).apply {
                    text = "No service limits configured yet. Add a distracting app or site below."
                    textSize = 12.5f
                    setTextColor(ctx.getColor(R.color.text_muted))
                    setPadding(0, (10 * dp).toInt(), 0, (4 * dp).toInt())
                })
            } else {
                LucentCore.quotas.forEach { q ->
                    val row = LinearLayout(ctx).apply {
                        orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL
                        setBackgroundResource(R.drawable.bg_well)
                        setPadding((10 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt())
                        layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (8 * dp).toInt() }
                    }
                    val left = LinearLayout(ctx).apply {
                        orientation = LinearLayout.VERTICAL
                        layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                    }
                    left.addView(TextView(ctx).apply { text = q.name; textSize = 13f; setTextColor(ctx.getColor(R.color.text_primary)) })
                    left.addView(TextView(ctx).apply { text = q.links; textSize = 11.5f; setTextColor(ctx.getColor(R.color.text_muted)) })
                    row.addView(left)

                    val alwaysBlocked = q.limitMin <= 0
                    val maxed = alwaysBlocked || q.usedMin >= q.limitMin
                    row.addView(TextView(ctx).apply {
                        text = if (alwaysBlocked) "Blocked" else "${q.usedMin} / ${q.limitMin} min"
                        textSize = 12f
                        setTextColor(ctx.getColor(if (maxed) R.color.accent_pink else R.color.accent_mint))
                        setPadding((6 * dp).toInt(), 0, (6 * dp).toInt(), 0)
                    })
                    row.addView(TextView(ctx).apply {
                        text = "×"; textSize = 13f; setTextColor(ctx.getColor(R.color.accent_pink)); setBackgroundResource(R.drawable.btn_glass)
                        setPadding((9 * dp).toInt(), (4 * dp).toInt(), (9 * dp).toInt(), (4 * dp).toInt())
                        layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() }
                        setOnClickListener {
                            LucentCore.nativeDeleteServiceGroup(q.id)
                            LucentCore.reloadAll()
                            rebuild()
                        }
                    })
                    qCard.addView(row)
                }
            }

            // Quick Add Quota form
            val nameEt = EditText(ctx).apply {
                hint = "Service name (for example, Short-Form Video)"
                setHintTextColor(ctx.getColor(R.color.text_muted))
                setTextColor(ctx.getColor(R.color.text_primary))
                textSize = 12.5f
                setBackgroundResource(R.drawable.bg_well)
                setPadding((10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (10 * dp).toInt() }
            }
            val addRow = LinearLayout(ctx).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (6 * dp).toInt() }
            }
            val minEt = EditText(ctx).apply {
                hint = "Minutes per day (0 blocks always)"
                setText("15")
                setHintTextColor(ctx.getColor(R.color.text_muted))
                setTextColor(ctx.getColor(R.color.text_primary))
                textSize = 12.5f
                setBackgroundResource(R.drawable.bg_well)
                setPadding((10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            }
            val addBtn = TextView(ctx).apply {
                text = "Add Limit"; textSize = 12.5f; gravity = Gravity.CENTER
                setTextColor(ctx.getColor(R.color.text_primary)); setBackgroundResource(R.drawable.btn_jewel)
                setPadding((14 * dp).toInt(), (8 * dp).toInt(), (14 * dp).toInt(), (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() }
                setOnClickListener {
                    val name = nameEt.text.toString().trim()
                    val mins = minEt.text.toString().trim().toIntOrNull() ?: 15
                    if (name.isEmpty()) {
                        Toast.makeText(ctx, "Enter a service name first.", Toast.LENGTH_SHORT).show()
                        return@setOnClickListener
                    }
                    LucentCore.nativeUpsertServiceGroup("", name, name, mins.coerceIn(0, 600))
                    LucentCore.reloadAll()
                    rebuild()
                }
            }
            addRow.addView(minEt)
            addRow.addView(addBtn)
            qCard.addView(nameEt)
            qCard.addView(addRow)
            root.addView(qCard)

            // 2. Test Rule Matching Card (real native evaluation)
            val cCard = LinearLayout(ctx).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundResource(R.drawable.bg_card)
                setPadding((14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt(), (14 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (12 * dp).toInt() }
            }
            cCard.addView(TextView(ctx).apply {
                text = "Test Rule Matching"; textSize = 14f; setTextColor(ctx.getColor(R.color.text_secondary))
            })
            val testRow = LinearLayout(ctx).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { topMargin = (8 * dp).toInt() }
            }
            val testEt = EditText(ctx).apply {
                hint = "Enter a link or window title"
                setHintTextColor(ctx.getColor(R.color.text_muted))
                setTextColor(ctx.getColor(R.color.text_primary))
                textSize = 12.5f
                setBackgroundResource(R.drawable.bg_well)
                setPadding((10 * dp).toInt(), (8 * dp).toInt(), (10 * dp).toInt(), (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            }
            val checkBtn = TextView(ctx).apply {
                text = "Check"; textSize = 12.5f; gravity = Gravity.CENTER
                setTextColor(ctx.getColor(R.color.text_primary)); setBackgroundResource(R.drawable.btn_glass)
                setPadding((14 * dp).toInt(), (8 * dp).toInt(), (14 * dp).toInt(), (8 * dp).toInt())
                layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginStart = (6 * dp).toInt() }
                setOnClickListener {
                    val target = testEt.text.toString().trim()
                    if (target.isEmpty()) {
                        Toast.makeText(ctx, "Enter a link or title first.", Toast.LENGTH_SHORT).show()
                        return@setOnClickListener
                    }
                    val res = LucentCore.evaluateGuard(target)
                    lastVerdictAllowed = res.allowed
                    lastVerdictText = "${if (res.allowed) "Allowed" else "Blocked"} (${res.source}, ${res.confidencePct}%)"
                    rebuild()
                }
            }
            testRow.addView(testEt)
            testRow.addView(checkBtn)
            cCard.addView(testRow)

            if (lastVerdictText.isNotEmpty()) {
                cCard.addView(TextView(ctx).apply {
                    text = lastVerdictText
                    textSize = 12.5f
                    setTextColor(ctx.getColor(if (lastVerdictAllowed) R.color.accent_mint else R.color.accent_pink))
                    setPadding(0, (8 * dp).toInt(), 0, 0)
                })
            }
            root.addView(cCard)
        }

        rebuild()
        return scroll
    }
}
