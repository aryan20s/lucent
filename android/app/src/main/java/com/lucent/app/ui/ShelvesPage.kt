package com.lucent.app.ui

import android.view.View
import android.view.ViewGroup
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.alarm.IntentLauncher

/** Personal Shelves: Pending, To-Watch, To-Play and Hobbies, the source of free-time suggestions. */
class ShelvesPage(host: MainActivity) : Page(host) {
    companion object {
        var tab = 0
    }

    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        content.addView(Ui.pageHeader(ctx, "Personal Shelves", listOf(
            Ui.button(ctx, "Add Item…", Btn.Primary) { Dialogs.shelfItem(host, null, tab) }
        )))
        content.addView(Segmented(ctx, LucentCore.SHELF_KINDS, tab) { tab = it; host.refresh() }
            .apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) } })

        val items = LucentCore.shelves().filter { it.kind == tab }
        if (items.isEmpty()) {
            val card = Ui.card(ctx)
            card.addView(Ui.placeholder(ctx, "No items in ${LucentCore.SHELF_KINDS[tab]}", "Save items here for free-time suggestions.", "Add Item…") {
                Dialogs.shelfItem(host, null, tab)
            })
            content.addView(card)
            return scroll
        }
        for (it in items) {
            val card = Ui.card(ctx)
            val head = Ui.hbox(ctx)
            head.addView(Ui.text(ctx, it.title, TextType.Title), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            if (it.progress.isNotEmpty()) head.addView(Ui.pill(ctx, it.progress, ctx.col(R.color.accent_cyan)))
            card.addView(head)
            val meta = "${it.estMinutes} min" + if (it.tinyAction.isNotEmpty()) "    ${it.tinyAction}" else ""
            card.addView(Ui.text(ctx, meta, TextType.Small, R.color.text_muted).apply { setPadding(0, ctx.px(4), 0, ctx.px(10)) })
            val actions = mutableListOf<View>()
            if (it.kind == 1 || it.progress.isNotEmpty()) {
                actions.add(Ui.button(ctx, "+1") {
                    LucentCore.nAdvanceShelf(it.id)
                    host.refresh()
                }.apply { contentDescription = "Next episode or step" })
            }
            actions.add(Ui.button(ctx, "5 min") { TodayPage.startShelf(host, it, true) })
            actions.add(Ui.button(ctx, "Open") {
                if (it.launchTarget.isEmpty()) host.toast("No link or app configured for this item.")
                else if (!IntentLauncher.launch(ctx, it.launchTarget)) host.toast("Could not open target. Check the address or app.")
            })
            actions.add(Ui.button(ctx, "Edit…") { Dialogs.shelfItem(host, it, tab) })
            card.addView(Ui.buttonRow(ctx, actions))
            content.addView(card)
        }
        return scroll
    }
}
