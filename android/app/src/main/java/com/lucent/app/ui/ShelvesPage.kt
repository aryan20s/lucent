package com.lucent.app.ui

import android.view.View
import android.view.ViewGroup
import android.widget.PopupMenu
import com.lucent.app.LucentCore
import com.lucent.app.MainActivity
import com.lucent.app.R
import com.lucent.app.alarm.IntentLauncher

/** Personal Shelves: the user's own lists, the source of free-time suggestions. */
class ShelvesPage(host: MainActivity) : Page(host) {
    companion object {
        private var shelfId = 0
    }

    override fun build(): View {
        val ctx = host
        val (scroll, content) = Ui.page(ctx)
        val lists = LucentCore.shelfLists()
        val shelf = lists.find { it.id == shelfId } ?: lists.firstOrNull()
        val addList = { Dialogs.shelfList(host, null) { shelfId = it } }

        if (shelf == null) {
            content.addView(Ui.pageHeader(ctx, "Personal Shelves", emptyList()))
            val card = Ui.card(ctx)
            card.addView(Ui.placeholder(ctx, "No shelves", "Shelves hold things to do, watch, or play in free time.", "Add Shelf…") { addList() })
            content.addView(card)
            return scroll
        }
        // A phone header holds two actions: adding an item stays in view, the lists have a menu
        val more = Ui.button(ctx, "⋮", Btn.Neutral, ButtonSize.Icon) {}
        more.contentDescription = "Shelf actions"
        more.setOnClickListener {
            val menu = PopupMenu(ctx, more)
            menu.menu.add(0, 0, 0, "Add Shelf…")
            menu.menu.add(0, 1, 1, "Edit ${shelf.name}…")
            menu.setOnMenuItemClickListener { item ->
                if (item.itemId == 0) addList() else Dialogs.shelfList(host, shelf) { shelfId = it }
                true
            }
            menu.show()
        }
        content.addView(Ui.pageHeader(ctx, "Personal Shelves", listOf(
            Ui.button(ctx, "Add Item…", Btn.Primary) { Dialogs.shelfItem(host, null, shelf.id) }, more
        )))
        content.addView(Ui.scrolling(Segmented(ctx, lists.map { it.name }, lists.indexOf(shelf)) { shelfId = lists[it].id; host.refresh() })
            .apply { layoutParams = Ui.lp().apply { bottomMargin = ctx.px(Dims.CARD_GAP) } })

        val items = LucentCore.shelves().filter { it.shelf == shelf.id }
        if (items.isEmpty()) {
            val card = Ui.card(ctx)
            card.addView(Ui.placeholder(ctx, "No items in ${shelf.name}", "Save items here for free-time suggestions.", "Add Item…") {
                Dialogs.shelfItem(host, null, shelf.id)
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
            if (it.dueLabel.isNotEmpty()) card.addView(Ui.text(ctx, it.dueLabel, TextType.Small, R.color.accent_amber).apply { setPadding(0, ctx.px(4), 0, 0) })
            val meta = "${it.estMinutes} min" + if (it.tinyAction.isNotEmpty()) "    ${it.tinyAction}" else ""
            card.addView(Ui.text(ctx, meta, TextType.Small, R.color.text_muted).apply { setPadding(0, ctx.px(4), 0, ctx.px(10)) })
            val actions = mutableListOf<View>()
            if (it.shelf == LucentCore.WATCH_SHELF || it.progress.isNotEmpty()) {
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
            actions.add(Ui.button(ctx, "Edit…") { Dialogs.shelfItem(host, it, shelf.id) })
            card.addView(Ui.buttonRow(ctx, actions))
            content.addView(card)
        }
        return scroll
    }
}
