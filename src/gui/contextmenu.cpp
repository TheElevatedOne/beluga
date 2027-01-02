// SPDX-License-Identifier: GPL-2.0-or-later
// Beluga: DolphinContextMenu. Menus for items, the empty view area, the trash
// and search results. Entries call window actions.
#include "mainwindow.hpp"

#include "app.hpp"
#include "archive.hpp"
#include "customactions.hpp"
#include "dialogs.hpp"
#include "openwith.hpp"
#include "places.hpp"
#include "settings.hpp"
#include "tabpage.hpp"

#include <algorithm>

namespace beluga {

GMenu *build_sort_menu();
GMenu *build_view_mode_menu();

namespace {

GMenu *sec(GMenu *parent)
{
    GMenu *s = g_menu_new();
    g_menu_append_section(parent, nullptr, G_MENU_MODEL(s));
    g_object_unref(s);
    return s;
}

// Entries the user took out in Configure Beluga › Context Menu, by action name without "win.".
bool hidden(const char *id)
{
    const auto &h = settings().ctxHidden;
    return std::find(h.begin(), h.end(), id) != h.end();
}

void item(GMenu *m, const char *label, const char *action, const char *icon = nullptr)
{
    const char *id = starts_with(action, "win.") ? action + 4 : action;
    if (!strcmp(id, "paste-into")) id = "paste";
    else if (!strcmp(id, "folder-properties")) id = "properties";
    if (hidden(id)) return;
    GMenuItem *mi = g_menu_item_new(label, action);
    if (icon) {
        GIcon *i = g_themed_icon_new(icon);
        g_menu_item_set_icon(mi, i);
        g_object_unref(i);
    }
    g_menu_append_item(m, mi);
    g_object_unref(mi);
}

void submenu(GMenu *m, const char *label, GMenuModel *sub, const char *icon)
{
    GMenuItem *mi = g_menu_item_new_submenu(label, sub);
    GIcon *i = g_themed_icon_new(icon);
    g_menu_item_set_icon(mi, i);
    g_object_unref(i);
    g_menu_append_item(m, mi);
    g_object_unref(mi);
}

void item_target(GMenu *m, const std::string &label, const char *action, GVariant *target, GIcon *icon = nullptr)
{
    GMenuItem *mi = g_menu_item_new(label.c_str(), nullptr);
    g_menu_item_set_action_and_target_value(mi, action, target);
    if (icon) g_menu_item_set_icon(mi, icon);
    g_menu_append_item(m, mi);
    g_object_unref(mi);
}

// Create New for the folder shown, or for the folder `dirUri` (the menu of a folder item, as in Dolphin).
void add_create_new(GMenu *m, const std::string &dirUri = {})
{
    if (hidden("create-new")) return;
    GMenu *sub = g_menu_new();
    GMenu *s = sec(sub);
    auto in = [&](const char *label, const char *kind, const char *action, const char *icon, const std::string &tpl = {}) {
        if (dirUri.empty()) {
            item(s, label, action, icon);
            return;
        }
        GIcon *i = g_themed_icon_new(icon);
        item_target(s, label, "win.create-in", g_variant_new("(sss)", kind, tpl.c_str(), dirUri.c_str()), i);
        g_object_unref(i);
    };
    in(_("Folder…"), "folder", "win.create-folder", "folder-new");
    in(_("Text File…"), "text", "win.create-file", "text-plain");
    in(_("Empty File…"), "empty", "win.create-empty-file", "document-new");
    in(_("Link to File or Folder…"), "link", "win.create-link", "insert-link");
    std::string tdir = user_dir(G_USER_DIRECTORY_TEMPLATES);
    if (!tdir.empty()) {
        std::vector<std::string> names;
        if (GDir *d = g_dir_open(tdir.c_str(), 0, nullptr)) {
            while (const char *n = g_dir_read_name(d))
                if (n[0] != '.' && g_file_test((tdir + "/" + n).c_str(), G_FILE_TEST_IS_REGULAR)) names.push_back(n);
            g_dir_close(d);
        }
        std::sort(names.begin(), names.end());
        if (!names.empty()) {
            GMenu *t = sec(sub);
            for (auto &n : names) {
                std::string path = tdir + "/" + n;
                char *ct = g_content_type_guess(n.c_str(), nullptr, 0, nullptr);
                GIcon *icon = g_content_type_get_icon(ct);
                if (dirUri.empty())
                    item_target(t, split_extension(n).first + "…", "win.new-from-template", g_variant_new_string(path.c_str()), icon);
                else
                    item_target(t, split_extension(n).first + "…", "win.create-in",
                                g_variant_new("(sss)", "template", path.c_str(), dirUri.c_str()), icon);
                g_object_unref(icon);
                g_free(ct);
            }
        }
    }
    submenu(m, _("Create New"), G_MENU_MODEL(sub), "list-add");
    g_object_unref(sub);
}

void add_copy_move(GMenu *m, MainWindow *w)
{
    TabPage *t = w->activeTab();
    for (int move = 0; move < 2; ++move) {
        GMenu *sub = g_menu_new();
        const char *action = move ? "win.move-to" : "win.copy-to";
        if (t && t->split() && !t->other(t->active())->view()->isVirtual()) {
            ViewContainer *o = t->other(t->active());
            item_target(sub, printf_str(_("Other View (%s)"), o->title().c_str()), action, g_variant_new_string(o->uri().c_str()));
        }
        for (auto &p : Places::instance().list()) {
            if (p.hidden || !starts_with(p.uri, "file:")) continue;
            GIcon *icon = g_themed_icon_new(p.icon.c_str());
            item_target(sub, p.label, action, g_variant_new_string(p.uri.c_str()), icon);
            g_object_unref(icon);
        }
        item_target(sub, _("Browse…"), action, g_variant_new_string("browse"));
        submenu(m, move ? _("Move To") : _("Copy To"), G_MENU_MODEL(sub), move ? "go-jump" : "edit-copy");
        g_object_unref(sub);
    }
}

void add_open_with(GMenu *m, const std::vector<BelugaItem *> &items)
{
    if (hidden("open-with")) {
        item(m, _("Open"), "win.open-selected", "document-open");
        return;
    }
    std::string mime = item_data(items[0]).mime;
    for (BelugaItem *it : items)
        if (item_data(it).mime != mime) {
            item(m, _("Open"), "win.open-selected", "document-open");
            item(m, _("Open With…"), "win.open-with", "document-open");
            return;
        }
    auto apps = apps_for_type(mime);
    if (!apps.empty()) {
        GAppInfo *def = apps[0].get();
        const char *id = g_app_info_get_id(def);
        if (id)
            menu_icon_item(m, printf_str(_("Open with %s"), g_app_info_get_display_name(def)), "win.open-with-app",
                           g_variant_new_string(id), g_app_info_get_icon(def));
    }
    GMenu *sub = g_menu_new();
    GMenu *s = sec(sub);
    for (size_t i = 1; i < apps.size() && i < 16; ++i) {
        const char *id = g_app_info_get_id(apps[i].get());
        if (!id) continue;
        menu_icon_item(s, g_app_info_get_display_name(apps[i].get()), "win.open-with-app", g_variant_new_string(id),
                       g_app_info_get_icon(apps[i].get()));
    }
    item(sec(sub), _("Other Application…"), "win.open-with");
    submenu(m, _("Open With"), G_MENU_MODEL(sub), "document-open");
    g_object_unref(sub);
}

void add_custom_actions(GMenu *m, const std::vector<BelugaItem *> &items)
{
    std::vector<ActionTarget> targets;
    for (BelugaItem *it : items) {
        const ItemData &d = item_data(it);
        targets.push_back({take(g_file_get_path(d.file.get())), d.uri, d.name, d.mime, d.isDir});
    }
    auto actions = load_custom_actions();
    GMenu *s = nullptr;
    for (size_t i = 0; i < actions.size(); ++i) {
        if (!action_applies(actions[i], targets)) continue;
        if (!s) s = sec(m);
        // A name from the icon theme or the path of an image. Below zero: run on the folder, not on the selection.
        GIcon *icon = icon_from_string(actions[i].icon.empty() ? std::string("system-run") : actions[i].icon);
        item_target(s, actions[i].name, "win.custom-action", g_variant_new_int32(targets.empty() ? -(int)i - 1 : (int)i), icon);
        if (icon) g_object_unref(icon);
    }
}

} // namespace

void MainWindow::showContextMenu(ViewContainer *c, int pos, double x, double y)
{
    containerActivated(c);
    updateActions();
    View *v = c->view();
    const Settings &st = settings();
    GMenu *m = g_menu_new();
    auto items = pos >= 0 ? v->selectedItems() : std::vector<BelugaItem *>();
    TabPage *t = activeTab();
    bool split = t && t->split();

    auto is_place = [](const std::string &uri) {
        for (auto &p : Places::instance().list())
            if (p.uri == uri) return true;
        return false;
    };
    // The order follows Dolphin's menus (dolphincontextmenu.cpp).
    if (items.empty()) {
        bool folder = !v->isTrash() && !v->isNetwork() && !v->isVirtual();
        if (v->isNetwork()) {
            item(sec(m), _("Add Network Location…"), "win.add-network-location", "folder-remote");
        } else if (folder) {
            GMenu *s = sec(m);
            add_create_new(s);
            item(s, _("Paste"), "win.paste", "edit-paste");
            if (st.ctxAddToPlaces && !is_place(v->location())) item(s, _("Add to Places"), "win.add-to-places", "list-add");
        }
        GMenu *s = sec(m);
        if (st.ctxSortBy) {
            GMenu *sort = build_sort_menu();
            submenu(s, _("Sort By"), G_MENU_MODEL(sort), "view-sort");
            g_object_unref(sort);
        }
        if (st.ctxViewMode) {
            GMenu *mode = build_view_mode_menu();
            submenu(s, _("View Mode"), G_MENU_MODEL(mode), "view-choose");
            g_object_unref(mode);
        }
        if (v->isTrash()) item(sec(m), _("Empty Trash"), "win.empty-trash", "trash-empty");
        s = sec(m);
        if (folder && st.ctxOpenTerminal) item(s, _("Open Terminal Here"), "win.open-terminal", "utilities-terminal");
        if (folder && st.ctxCopyLocation) item(s, _("Copy Location"), "win.copy-location", "edit-copy-path");
        item(s, _("Show Hidden Files"), "win.show-hidden");
        if (!v->isVirtual()) item(s, _("Remember View for This Folder"), "win.remember-view", "document-save");
        if (!v->isVirtual() && !v->isNetwork()) {
            item(s, _("Disk Usage"), "win.disk-usage", "drive-harddisk");
            if (folder) add_custom_actions(m, {});
            item(sec(m), _("Properties"), "win.folder-properties", "document-properties");
        }
    } else if (v->isTrash()) {
        item(sec(m), _("Restore"), "win.restore", "edit-undo");
        item(sec(m), _("Copy"), "win.copy", "edit-copy");
        item(sec(m), _("Delete"), "win.delete", "edit-delete");
        item(sec(m), _("Properties"), "win.properties", "document-properties");
    } else if (v->isNetwork()) {
        // Servers: open them, or take them out of Places (which is where Network lists them from).
        GMenu *s = sec(m);
        if (items.size() == 1) item(s, _("Open"), "win.open-selected", "document-open");
        if (st.ctxOpenInNewTab) item(s, items.size() == 1 ? _("Open in New Tab") : _("Open in New Tabs"), "win.open-in-new-tab", "tab-new");
        if (st.ctxOpenInNewWindow) item(s, _("Open in New Window"), "win.open-in-new-window", "window-new");
        s = sec(m);
        if (st.ctxCopyLocation) item(s, _("Copy Location"), "win.copy-location", "edit-copy-path");
        s = sec(m);
        item(s, _("Rename…"), "win.rename", "edit-rename");
        item(s, _("Remove"), "win.remove-network-place", "list-remove");
    } else {
        bool allDirs = std::all_of(items.begin(), items.end(), [](BelugaItem *i) { return item_data(i).isDir; });
        bool anyDir = std::any_of(items.begin(), items.end(), [](BelugaItem *i) { return item_data(i).isDir; });
        // Entries of an archive open as extracted copies; other programs can't read them in place.
        bool inArchive = archive::is_archive_uri(v->location());
        GMenu *s = sec(m);
        if (allDirs) {
            if (items.size() == 1) item(s, _("Open"), "win.open-selected", "document-open");
            if (st.ctxOpenInNewTab) item(s, items.size() == 1 ? _("Open in New Tab") : _("Open in New Tabs"), "win.open-in-new-tab", "tab-new");
            if (st.ctxOpenInNewWindow) item(s, _("Open in New Window"), "win.open-in-new-window", "window-new");
            if (st.ctxOpenInSplitView && items.size() == 1) item(s, _("Open in Split View"), "win.open-in-split-view", "view-split-left-right");
        } else if (!anyDir && !inArchive) {
            add_open_with(s, items);
            const ItemData &d0 = item_data(items[0]);
            if (items.size() == 1 && archive::can_browse(d0.mime, d0.name) && g_file_is_native(d0.file.get()))
                item(s, _("Open in Beluga"), "win.browse-archive", "folder-open");
        } else {
            item(s, _("Open"), "win.open-selected", "document-open");
        }
        if (v->isVirtual() && !inArchive) item(s, _("Open Containing Folder"), "win.open-containing-folder", "document-open-folder");
        bool single = items.size() == 1;
        const ItemData &first = item_data(items[0]);
        if (single && first.isLink) item(s, _("Show Target"), "win.show-target", "go-jump");
        if (single && allDirs && !inArchive && g_file_is_native(first.file.get())) add_create_new(s, first.uri);
        s = sec(m);
        item(s, _("Cut"), "win.cut", "edit-cut");
        item(s, _("Copy"), "win.copy", "edit-copy");
        if (st.ctxCopyLocation) item(s, _("Copy Location"), "win.copy-location", "edit-copy-path");
        if (single && allDirs) item(s, _("Paste into Folder"), "win.paste-into", "edit-paste");
        else if (!single && !v->isVirtual()) item(s, _("Paste"), "win.paste", "edit-paste");
        if (st.ctxDuplicateHere && !v->isVirtual()) item(s, _("Duplicate Here"), "win.duplicate", "edit-copy");
        item(s, _("Rename…"), "win.rename", "edit-rename");
        if (single && allDirs && st.ctxAddToPlaces && !is_place(first.uri)) item(s, _("Add to Places"), "win.add-to-places", "list-add");
        s = sec(m);
        item(s, _("Move to Trash"), "win.move-to-trash", "user-trash");
        if (st.ctxDeletePermanently) item(s, _("Delete"), "win.delete", "edit-delete");
        s = sec(m);
        if (st.ctxOpenTerminal) item(s, _("Open Terminal Here"), "win.open-terminal-here", "utilities-terminal");
        if (single && allDirs) item(s, _("Disk Usage"), "win.disk-usage", "drive-harddisk");
        if (!inArchive) add_custom_actions(m, items);
        s = sec(m);
        if (st.ctxCopyMoveMenu) add_copy_move(s, this);
        if (split && st.ctxCopyToOtherView) item(s, _("Copy to Other View"), "win.copy-to-other-view", "edit-copy");
        if (split && st.ctxMoveToOtherView) item(s, _("Move to Other View"), "win.move-to-other-view", "go-jump");
        item(sec(m), _("Properties"), "win.properties", "document-properties");
    }
    popup_menu(v->itemView()->widget(), G_MENU_MODEL(m), x, y);
    g_object_unref(m);
}

} // namespace beluga
