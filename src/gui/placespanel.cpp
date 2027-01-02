// SPDX-License-Identifier: GPL-2.0-or-later
#include "placespanel.hpp"

#include "devices.hpp"
#include "dialogs.hpp"
#include "fileops.hpp"
#include "gtkutil.hpp"
#include "places.hpp"
#include "settings.hpp"
#include "trash.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <thread>

namespace beluga {

std::vector<PlaceSection> section_order();
void show_sections_dialog(GtkWidget *parent);

namespace {

struct RowData {
    std::string key;        // "place:<index>" or "device:<id>"
    std::string uri;        // target folder ("" for unmounted devices)
    std::string section;
    int placeIndex = -1;
    std::string deviceId;
};

// Free space of mounted devices, by mount folder. Asked on a worker thread: for a phone or a network mount the answer
// can take seconds, and an unreachable mount never answers; the panel must not wait for it.
struct Space {
    guint64 total = 0, free = 0;
    bool known = false, asking = false;
    gint64 at = 0;
};
std::map<std::string, Space> &space_cache()
{
    static std::map<std::string, Space> m;
    return m;
}
std::set<PlacesPanel *> &live_panels()
{
    static std::set<PlacesPanel *> s;
    return s;
}

void show_space(GtkWidget *bar, const Space &sp)
{
    gtk_widget_set_visible(bar, sp.known);
    if (!sp.known) return;
    gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), 1.0 - (double)sp.free / sp.total);
    gtk_widget_set_tooltip_text(bar, printf_str(_("%s free of %s"), format_size(sp.free).c_str(), format_size(sp.total).c_str()).c_str());
}

RowData *row_data(GtkListBoxRow *row)
{
    return row ? static_cast<RowData *>(g_object_get_data(G_OBJECT(row), "beluga-row")) : nullptr;
}

} // namespace

PlacesPanel::PlacesPanel()
{
    root_ = gtk_scrolled_window_new();
    g_object_ref_sink(root_);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(root_), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_add_css_class(root_, "beluga-places");
    list_ = gtk_list_box_new();
    gtk_widget_add_css_class(list_, "navigation-sidebar");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list_), GTK_SELECTION_SINGLE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(root_), list_);
    gtk_list_box_set_header_func(GTK_LIST_BOX(list_), [](GtkListBoxRow *row, GtkListBoxRow *before, gpointer) {
        RowData *d = row_data(row), *b = row_data(before);
        if (!d || (b && b->section == d->section)) {
            gtk_list_box_row_set_header(row, nullptr);
            return;
        }
        GtkWidget *l = gtk_label_new(d->section.c_str());
        gtk_widget_add_css_class(l, "places-header");
        gtk_widget_add_css_class(l, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_list_box_row_set_header(row, l);
    }, nullptr, nullptr);
    g_signal_connect(list_, "row-activated", CB([](GtkListBox *, GtkListBoxRow *row, gpointer p) {
        auto *pp = static_cast<PlacesPanel *>(p);
        if (!pp->rebuilding_) pp->activateRow(row, false);
    }), this);

    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
    g_signal_connect(click, "pressed", CB([](GtkGestureClick *g, int, double x, double y, gpointer p) {
        auto *pp = static_cast<PlacesPanel *>(p);
        guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
        GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(pp->list_), (int)y);
        if (b == GDK_BUTTON_MIDDLE && row) {
            pp->activateRow(row, true);
            gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
        } else if (b == GDK_BUTTON_SECONDARY) {
            pp->showMenu(row, x, y);
            gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
        }
    }), this);
    gtk_widget_add_controller(list_, GTK_EVENT_CONTROLLER(click));

    // Files dropped on an entry go there; folders dropped elsewhere become places.
    GtkDropTarget *dt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GdkDragAction(GDK_ACTION_COPY | GDK_ACTION_MOVE | GDK_ACTION_LINK));
    g_signal_connect(dt, "drop", CB([](GtkDropTarget *t, const GValue *v, double x, double y, gpointer p) -> gboolean {
        auto *pp = static_cast<PlacesPanel *>(p);
        auto *files = static_cast<GdkFileList *>(g_value_get_boxed(v));
        GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(pp->list_), (int)y);
        RowData *d = row_data(row);
        GdkModifierType mods = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(t));
        if (d && !d->uri.empty() && !is_search_uri(d->uri) && !is_recent_uri(d->uri)) {
            if (is_trash_uri(d->uri)) {
                if (pp->onDrop) pp->onDrop(nullptr, files, mods, pp->list_, x, y);
            } else {
                Ref<GFile> dest(g_file_new_for_uri(d->uri.c_str()));
                if (pp->onDrop) pp->onDrop(dest.get(), files, mods, pp->list_, x, y);
            }
            return TRUE;
        }
        GSList *l = gdk_file_list_get_files(files);
        for (GSList *i = l; i; i = i->next) {
            GFile *f = G_FILE(i->data);
            if (g_file_query_file_type(f, G_FILE_QUERY_INFO_NONE, nullptr) != G_FILE_TYPE_DIRECTORY) continue;
            std::string u = file_uri(f);
            if (Places::instance().indexOf(u) >= 0) continue;
            Places::instance().add({take(g_file_get_basename(f)), u, Places::iconForUri(u), false});
        }
        g_slist_free(l);
        return TRUE;
    }), this);
    gtk_widget_add_controller(list_, GTK_EVENT_CONTROLLER(dt));

    // Reordering places by dragging rows.
    GtkDropTarget *rt = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_MOVE);
    g_signal_connect(rt, "drop", CB([](GtkDropTarget *, const GValue *v, double, double y, gpointer p) -> gboolean {
        auto *pp = static_cast<PlacesPanel *>(p);
        std::string s = g_value_get_string(v) ? g_value_get_string(v) : "";
        if (!starts_with(s, "beluga-place:")) return FALSE;
        int from = std::atoi(s.c_str() + strlen("beluga-place:"));
        GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(pp->list_), (int)y);
        RowData *d = row_data(row);
        int to = d && d->placeIndex >= 0 ? d->placeIndex : (int)Places::instance().list().size();
        if (d && d->placeIndex >= 0 && from < to) to++;
        Places::instance().move(from, to);
        return TRUE;
    }), this);
    gtk_widget_add_controller(list_, GTK_EVENT_CONTROLLER(rt));

    placesListener_ = Places::instance().addListener([this] { rebuild(); });
    devicesListener_ = DeviceManager::instance().addListener([this] { rebuild(); });
    settingsListener_ = add_settings_listener([this] { rebuild(); });
    trashListener_ = trash::add_empty_listener([this] { rebuild(); });
    live_panels().insert(this);
    DeviceManager::instance().init();
    rebuild();
}

PlacesPanel::~PlacesPanel()
{
    Places::instance().removeListener(placesListener_);
    DeviceManager::instance().removeListener(devicesListener_);
    remove_settings_listener(settingsListener_);
    trash::remove_empty_listener(trashListener_);
    live_panels().erase(this);
    // A context menu that is still open hangs off root_.
    for (GtkWidget *c = gtk_widget_get_first_child(root_), *next; c; c = next) {
        next = gtk_widget_get_next_sibling(c);
        if (GTK_IS_POPOVER(c)) gtk_widget_unparent(c);
    }
    g_object_unref(root_);
}

void PlacesPanel::focus() { gtk_widget_grab_focus(list_); }

void PlacesPanel::spaceChanged(const std::string &mountPath)
{
    auto it = spaceBars_.find(mountPath);
    if (it != spaceBars_.end()) show_space(it->second, space_cache()[mountPath]);
}

void PlacesPanel::rebuild()
{
    spaceBars_.clear();   // the bars go away with their rows
    rebuilding_ = true;
    list_box_remove_rows(GTK_LIST_BOX(list_));
    const Settings &s = settings();
    auto hiddenSection = [&](PlaceSection sec) {
        return !s.showHiddenPlaces
            && std::find(s.hiddenPlaceSections.begin(), s.hiddenPlaceSections.end(), section_id(sec)) != s.hiddenPlaceSections.end();
    };
    int iconSize = s.placesIconSize > 0 ? s.placesIconSize : 22;

    auto makeRow = [&](RowData *d, const std::string &label, const std::string &icon, bool dim, GtkWidget *extra, GtkWidget *trailing) {
        GtkWidget *row = gtk_list_box_row_new();
        g_object_set_data_full(G_OBJECT(row), "beluga-row", d, [](gpointer p) { delete static_cast<RowData *>(p); });
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GIcon *gi = icon_from_string(icon.empty() ? std::string("folder") : icon);   // a name or an image path
        GtkWidget *img = gtk_image_new_from_gicon(gi);
        g_object_unref(gi);
        gtk_image_set_pixel_size(GTK_IMAGE(img), iconSize);
        gtk_box_append(GTK_BOX(box), img);
        GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(texts, TRUE);
        GtkWidget *l = gtk_label_new(label.c_str());
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(texts), l);
        if (extra) gtk_box_append(GTK_BOX(texts), extra);
        gtk_box_append(GTK_BOX(box), texts);
        if (trailing) gtk_box_append(GTK_BOX(box), trailing);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
        if (dim) gtk_widget_add_css_class(row, "dim-label");
        gtk_widget_set_tooltip_text(row, d->uri.empty() ? label.c_str() : display_location(d->uri).c_str());
        if (d->placeIndex >= 0) {
            GtkDragSource *src = gtk_drag_source_new();
            gtk_drag_source_set_actions(src, GDK_ACTION_MOVE);
            std::string payload = "beluga-place:" + std::to_string(d->placeIndex);
            GValue v = G_VALUE_INIT;
            g_value_init(&v, G_TYPE_STRING);
            g_value_set_string(&v, payload.c_str());
            GdkContentProvider *content = gdk_content_provider_new_for_value(&v);
            gtk_drag_source_set_content(src, content);
            g_object_unref(content);
            g_value_unset(&v);
            gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(src));
        }
        gtk_list_box_append(GTK_LIST_BOX(list_), row);
        return row;
    };

    auto addDevices = [&](auto &makeRow) {
        for (auto &dev : DeviceManager::instance().devices()) {
            bool hidden = std::find(s.hiddenDevices.begin(), s.hiddenDevices.end(), dev.key) != s.hiddenDevices.end();
            if (hidden && !s.showHiddenPlaces) continue;
            auto *d = new RowData{"device:" + dev.id, dev.uri, section_title(PlaceSection::Devices), -1, dev.id};
            GtkWidget *bar = nullptr;
            if (!dev.mountPath.empty()) {
                Space &sp = space_cache()[dev.mountPath];
                bar = gtk_level_bar_new_for_interval(0, 1);
                gtk_widget_add_css_class(bar, "places-usage");
                show_space(bar, sp);
                spaceBars_[dev.mountPath] = bar;
                if (!sp.asking && (!sp.known || g_get_monotonic_time() - sp.at > 5 * G_USEC_PER_SEC)) {
                    sp.asking = true;
                    std::string path = dev.mountPath;
                    std::thread([path] {
                        guint64 total = 0, free = 0;
                        Ref<GFile> f(g_file_new_for_path(path.c_str()));
                        bool ok = filesystem_space(f.get(), total, free);
                        run_on_main([path, ok, total, free] {
                            Space &s = space_cache()[path];
                            s.asking = false;
                            s.at = g_get_monotonic_time();
                            s.known = ok;
                            s.total = total;
                            s.free = free;
                            for (PlacesPanel *panel : live_panels()) panel->spaceChanged(path);
                        });
                    }).detach();
                }
            }
            GtkWidget *eject = nullptr;
            bool mounted = !dev.uri.empty();
            if ((dev.removable && (mounted || dev.canEject || dev.canPowerOff)) || (dev.network && mounted && dev.canUnmount)) {
                eject = gtk_button_new_from_icon_name("media-eject");
                gtk_widget_add_css_class(eject, "flat");
                gtk_widget_set_tooltip_text(eject, dev.network ? _("Unmount") : _("Safely Remove"));
                gtk_widget_set_valign(eject, GTK_ALIGN_CENTER);
                g_object_set_data_full(G_OBJECT(eject), "beluga-id", g_strdup(dev.id.c_str()), g_free);
                g_signal_connect(eject, "clicked", CB([](GtkButton *b, gpointer p) {
                    auto *pp = static_cast<PlacesPanel *>(p);
                    pp->menuKey_ = std::string("device:") + static_cast<const char *>(g_object_get_data(G_OBJECT(b), "beluga-id"));
                    pp->runRowAction("eject");
                }), this);
            }
            makeRow(d, dev.label, dev.icon, hidden, bar, eject);
        }
        };
    const auto &places = Places::instance().list();
    bool trashFull = !trash::is_empty_cached();
    for (PlaceSection sec : section_order()) {
        if (hiddenSection(sec)) continue;
        if (sec == PlaceSection::Devices) {
            addDevices(makeRow);
            continue;
        }
        for (size_t i = 0; i < places.size(); ++i) {
            const Place &p = places[i];
            if (section_for_uri(p.uri) != sec) continue;
            if (p.hidden && !s.showHiddenPlaces) continue;
            auto *d = new RowData{"place:" + std::to_string(i), p.uri, section_title(sec), (int)i, {}};
            std::string icon = p.icon;
            if (is_trash_uri(p.uri)) icon = trashFull ? "user-trash-full" : "user-trash";
            makeRow(d, p.label, icon, p.hidden, nullptr, nullptr);
        }
    }
    rebuilding_ = false;
    setCurrentUri(current_);
}

// The sections in the order the user set (Configure Sections…); any missing ones at the end.
std::vector<PlaceSection> section_order()
{
    static const PlaceSection all[] = {PlaceSection::Places, PlaceSection::Remote, PlaceSection::Recent, PlaceSection::Search,
                                       PlaceSection::Devices};
    std::vector<PlaceSection> out;
    for (auto &id : settings().placeSectionOrder)
        for (PlaceSection s : all)
            if (id == section_id(s) && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    for (PlaceSection s : all)
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    return out;
}

// Configure Sections…: which sections show, and their order.
void show_sections_dialog(GtkWidget *parent)
{
    struct Ui {
        GtkWidget *win, *list;
        std::vector<PlaceSection> order;
        std::vector<std::string> hidden;
    };
    auto *ui = new Ui{gtk_window_new(), gtk_list_box_new(), section_order(), settings().hiddenPlaceSections};
    GtkWidget *win = ui->win;
    g_object_set_data_full(G_OBJECT(win), "beluga-ui", ui, [](gpointer p) { delete static_cast<Ui *>(p); });
    gtk_window_set_title(GTK_WINDOW(win), _("Configure Sections"));
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    if (GtkWindow *pw = window_of(parent)) gtk_window_set_transient_for(GTK_WINDOW(win), pw);
    gtk_window_set_default_size(GTK_WINDOW(win), 360, -1);
    gtk_widget_add_css_class(win, "beluga-dialog");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    for (auto side : {&gtk_widget_set_margin_start, &gtk_widget_set_margin_end, &gtk_widget_set_margin_top, &gtk_widget_set_margin_bottom})
        (*side)(box, 12);
    set_window_child(GTK_WINDOW(win), box);
    GtkWidget *hint = gtk_label_new(_("Ticked sections show in the Places panel, in this order."));
    gtk_label_set_xalign(GTK_LABEL(hint), 0);
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_box_append(GTK_BOX(box), hint);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *frame = gtk_frame_new(nullptr);
    gtk_frame_set_child(GTK_FRAME(frame), ui->list);
    gtk_widget_set_hexpand(frame, TRUE);
    gtk_box_append(GTK_BOX(row), frame);
    GtkWidget *moves = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_valign(moves, GTK_ALIGN_CENTER);
    GtkWidget *upB = gtk_button_new(), *downB = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(upB), action_image("go-up"));
    gtk_button_set_child(GTK_BUTTON(downB), action_image("go-down"));
    gtk_widget_set_tooltip_text(upB, _("Move Up"));
    gtk_widget_set_tooltip_text(downB, _("Move Down"));
    gtk_box_append(GTK_BOX(moves), upB);
    gtk_box_append(GTK_BOX(moves), downB);
    gtk_box_append(GTK_BOX(row), moves);
    gtk_box_append(GTK_BOX(box), row);
    static void (*fill)(Ui *, int) = [](Ui *ui, int select) {
        list_box_remove_rows(GTK_LIST_BOX(ui->list));
        for (PlaceSection s : ui->order) {
            GtkWidget *c = gtk_check_button_new_with_label(section_title(s));
            bool hidden = std::find(ui->hidden.begin(), ui->hidden.end(), section_id(s)) != ui->hidden.end();
            gtk_check_button_set_active(GTK_CHECK_BUTTON(c), !hidden);
            g_object_set_data(G_OBJECT(c), "beluga-id", (gpointer)section_id(s));
            g_signal_connect(c, "toggled", CB([](GtkCheckButton *b, gpointer p) {
                auto *ui = static_cast<Ui *>(p);
                std::string id = static_cast<const char *>(g_object_get_data(G_OBJECT(b), "beluga-id"));
                ui->hidden.erase(std::remove(ui->hidden.begin(), ui->hidden.end(), id), ui->hidden.end());
                if (!gtk_check_button_get_active(b)) ui->hidden.push_back(id);
            }), ui);
            gtk_widget_set_margin_start(c, 6);
            gtk_list_box_append(GTK_LIST_BOX(ui->list), c);
        }
        if (select >= 0)
            if (GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ui->list), select))
                gtk_list_box_select_row(GTK_LIST_BOX(ui->list), r);
    };
    fill(ui, 0);
    auto move = [](Ui *ui, int by) {
        GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(ui->list));
        if (!r) return;
        int i = gtk_list_box_row_get_index(r), j = i + by;
        if (j < 0 || j >= (int)ui->order.size()) return;
        std::swap(ui->order[i], ui->order[j]);
        fill(ui, j);
    };
    static auto moveF = move;
    g_signal_connect(upB, "clicked", CB([](GtkButton *, gpointer p) { moveF(static_cast<Ui *>(p), -1); }), ui);
    g_signal_connect(downB, "clicked", CB([](GtkButton *, gpointer p) { moveF(static_cast<Ui *>(p), 1); }), ui);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    GtkWidget *cancel = gtk_button_new_with_mnemonic(_("_Cancel"));
    GtkWidget *ok = gtk_button_new_with_mnemonic(_("_OK"));
    gtk_widget_add_css_class(ok, "suggested-action");
    gtk_box_append(GTK_BOX(buttons), cancel);
    gtk_box_append(GTK_BOX(buttons), ok);
    gtk_box_append(GTK_BOX(box), buttons);
    g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), win);
    g_signal_connect(ok, "clicked", CB([](GtkButton *, gpointer p) {
        auto *ui = static_cast<Ui *>(p);
        Settings &s = settings();
        s.placeSectionOrder.clear();
        for (PlaceSection sec : ui->order) s.placeSectionOrder.push_back(section_id(sec));
        s.hiddenPlaceSections = ui->hidden;
        s.save();
        notify_settings_changed();
        gtk_window_destroy(GTK_WINDOW(ui->win));
    }), ui);
    gtk_window_present(GTK_WINDOW(win));
}

void PlacesPanel::setCurrentUri(const std::string &uri)
{
    current_ = uri;
    rebuilding_ = true;
    GtkListBoxRow *best = nullptr;
    size_t bestLen = 0;
    for (GtkWidget *c = gtk_widget_get_first_child(list_); c; c = gtk_widget_get_next_sibling(c)) {
        if (!GTK_IS_LIST_BOX_ROW(c)) continue;
        RowData *d = row_data(GTK_LIST_BOX_ROW(c));
        if (!d || d->uri.empty()) continue;
        std::string u = d->uri;
        while (u.size() > 1 && u.back() == '/' && !ends_with(u, ":///")) u.pop_back();
        bool match = uri == u || uri == d->uri || (!is_virtual_uri(u) && starts_with(uri, u) && uri.size() > u.size() && uri[u.size()] == '/');
        if (match && u.size() > bestLen) {
            best = GTK_LIST_BOX_ROW(c);
            bestLen = u.size();
        }
    }
    if (best) gtk_list_box_select_row(GTK_LIST_BOX(list_), best);
    else gtk_list_box_unselect_all(GTK_LIST_BOX(list_));
    rebuilding_ = false;
}

// Mounts a device, asking for the passphrase of an encrypted one, and opens it when asked to.
void PlacesPanel::mountDevice(const std::string &id, bool open, bool newTab)
{
    const Device *dev = DeviceManager::instance().find(id);
    if (!dev) return;
    auto done = [this, alive = std::weak_ptr<void>(life_), open, newTab](bool ok, const std::string &result) {
        if (alive.expired()) return;
        if (!ok) {
            if (onError) onError(printf_str(_("Could not mount the device: %s"), result.c_str()));
            return;
        }
        if (!open || result.empty()) return;
        if (newTab && onOpenInNewTab) onOpenInNewTab(result);
        else if (onNavigate) onNavigate(result);
    };
    if (dev->locked) {
        ask_passphrase(root_, _("Unlock"), dev->label + "\n" + _("Password:"),
                       [id, done](const std::string &passphrase) { DeviceManager::instance().unlock(id, passphrase, done); });
        return;
    }
    GtkRoot *win = gtk_widget_get_root(root_);
    DeviceManager::instance().mount(id, gtk_mount_operation_new(win && GTK_IS_WINDOW(win) ? GTK_WINDOW(win) : nullptr), done);
}

void PlacesPanel::activateRow(GtkListBoxRow *row, bool newTab)
{
    RowData *d = row_data(row);
    if (!d) return;
    if (!d->deviceId.empty() && d->uri.empty()) {
        mountDevice(d->deviceId, true, newTab);
        return;
    }
    if (newTab && onOpenInNewTab) onOpenInNewTab(d->uri);
    else if (onNavigate) onNavigate(d->uri);
}

void PlacesPanel::showMenu(GtkListBoxRow *row, double x, double y)
{
    RowData *d = row_data(row);
    menuKey_ = d ? d->key : std::string();
    GSimpleActionGroup *group = g_simple_action_group_new();
    static const char *names[] = {"open-new-tab", "open-new-window", "open-split", "edit", "remove", "hide", "show-all", "hide-section",
                                  "add", "mount", "unmount", "eject", "empty-trash", "properties", "sections", nullptr};
    // Entries with two states get a check mark instead of a label that changes.
    const Settings &cfg = settings();
    bool entryHidden = false, sectionHidden = false;
    if (d) {
        if (d->placeIndex >= 0) entryHidden = Places::instance().list()[d->placeIndex].hidden;
        else if (const Device *dev = d->deviceId.empty() ? nullptr : DeviceManager::instance().find(d->deviceId))
            entryHidden = std::find(cfg.hiddenDevices.begin(), cfg.hiddenDevices.end(), dev->key) != cfg.hiddenDevices.end();
        for (PlaceSection sec : {PlaceSection::Places, PlaceSection::Remote, PlaceSection::Recent, PlaceSection::Search, PlaceSection::Devices})
            if (d->section == section_title(sec))
                sectionHidden = std::find(cfg.hiddenPlaceSections.begin(), cfg.hiddenPlaceSections.end(), section_id(sec)) != cfg.hiddenPlaceSections.end();
    }
    for (int i = 0; names[i]; ++i) {
        std::string n = names[i];
        GSimpleAction *a = n == "hide" ? g_simple_action_new_stateful(names[i], nullptr, g_variant_new_boolean(entryHidden))
                         : n == "hide-section" ? g_simple_action_new_stateful(names[i], nullptr, g_variant_new_boolean(sectionHidden))
                         : n == "show-all" ? g_simple_action_new_stateful(names[i], nullptr, g_variant_new_boolean(cfg.showHiddenPlaces))
                         : g_simple_action_new(names[i], nullptr);
        g_object_set_data_full(G_OBJECT(a), "beluga-name", g_strdup(names[i]), g_free);
        g_signal_connect(a, "activate", CB([](GSimpleAction *a, GVariant *, gpointer p) {
            static_cast<PlacesPanel *>(p)->runRowAction(static_cast<const char *>(g_object_get_data(G_OBJECT(a), "beluga-name")));
        }), this);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(a));
        g_object_unref(a);
    }
    gtk_widget_insert_action_group(root_, "places", G_ACTION_GROUP(group));
    g_object_unref(group);

    GMenu *m = g_menu_new();
    auto section = [&]() {
        GMenu *s = g_menu_new();
        g_menu_append_section(m, nullptr, G_MENU_MODEL(s));
        g_object_unref(s);
        return s;
    };
    auto add = [](GMenu *to, const char *label, const char *action, const char *icon) {
        GMenuItem *mi = g_menu_item_new(label, action);
        GIcon *i = g_themed_icon_new(icon);
        g_menu_item_set_icon(mi, i);
        g_object_unref(i);
        g_menu_append_item(to, mi);
        g_object_unref(mi);
    };
    // The order follows Dolphin's Places menu.
    if (d) {
        const Device *dev = d->deviceId.empty() ? nullptr : DeviceManager::instance().find(d->deviceId);
        GMenu *s = section();
        if (!d->uri.empty()) {
            add(s, _("Open in New Tab"), "places.open-new-tab", "tab-new");
            add(s, _("Open in New Window"), "places.open-new-window", "window-new");
            if (onOpenInSplitView) add(s, _("Open in Split View"), "places.open-split", "view-split-left-right");
        }
        if (!d->uri.empty() && !is_virtual_uri(d->uri)) add(s, _("Properties"), "places.properties", "document-properties");
        if (is_trash_uri(d->uri)) add(section(), _("Empty Trash"), "places.empty-trash", "trash-empty");
        if (dev) {
            GMenu *ds = section();
            if (dev->uri.empty()) add(ds, dev->locked ? _("Unlock") : _("Mount"), "places.mount", "media-mount");
            else if (dev->mountPath != "/" && dev->canUnmount) add(ds, _("Unmount"), "places.unmount", "media-eject");
            if (dev->removable || dev->canEject || dev->canPowerOff) add(ds, _("Safely Remove"), "places.eject", "media-eject");
        }
        GMenu *ps = section();
        if (d->placeIndex >= 0) {
            add(ps, _("Edit…"), "places.edit", "edit-entry");
            add(ps, _("Remove"), "places.remove", "edit-delete");
        }
        if (d->placeIndex >= 0 || dev) g_menu_append(ps, _("Hide"), "places.hide");
        g_menu_append(ps, printf_str(_("Hide Section '%s'"), d->section.c_str()).c_str(), "places.hide-section");
    }
    GMenu *s = section();
    add(s, _("Add Entry…"), "places.add", "list-add");
    add(s, _("Configure Sections…"), "places.sections", "configure");
    g_menu_append(s, _("Show All Entries"), "places.show-all");
    // The menu hangs off the scrolled window, not the list box: GtkListBox can't remove a child that
    // isn't a row, so rebuilding or disposing it with the menu attached loops forever.
    graphene_point_t in = GRAPHENE_POINT_INIT((float)x, (float)y), pt = in;
    if (!gtk_widget_compute_point(list_, root_, &in, &pt)) pt = in;
    popup_menu(root_, G_MENU_MODEL(m), pt.x, pt.y);
    g_object_unref(m);
}

void PlacesPanel::runMenuAction(int placeIndex, const std::string &action)
{
    for (GtkWidget *c = gtk_widget_get_first_child(list_); c; c = gtk_widget_get_next_sibling(c)) {
        if (!GTK_IS_LIST_BOX_ROW(c)) continue;
        RowData *d = row_data(GTK_LIST_BOX_ROW(c));
        if (!d || d->placeIndex != placeIndex) continue;
        graphene_point_t in = GRAPHENE_POINT_INIT(4, 4), pt = GRAPHENE_POINT_INIT(0, 0);
        if (!gtk_widget_compute_point(c, list_, &in, &pt)) pt = GRAPHENE_POINT_INIT(0, 0);
        showMenu(GTK_LIST_BOX_ROW(c), pt.x, pt.y);
        runRowAction(action);
        return;
    }
}

std::vector<std::string> PlacesPanel::deviceLabels() const
{
    std::vector<std::string> out;
    for (GtkWidget *c = gtk_widget_get_first_child(list_); c; c = gtk_widget_get_next_sibling(c)) {
        RowData *d = GTK_IS_LIST_BOX_ROW(c) ? row_data(GTK_LIST_BOX_ROW(c)) : nullptr;
        const Device *dev = d && !d->deviceId.empty() ? DeviceManager::instance().find(d->deviceId) : nullptr;
        if (dev) out.push_back(dev->label);
    }
    return out;
}

bool PlacesPanel::runDeviceAction(const std::string &label, const std::string &action)
{
    for (GtkWidget *c = gtk_widget_get_first_child(list_); c; c = gtk_widget_get_next_sibling(c)) {
        RowData *d = GTK_IS_LIST_BOX_ROW(c) ? row_data(GTK_LIST_BOX_ROW(c)) : nullptr;
        const Device *dev = d && !d->deviceId.empty() ? DeviceManager::instance().find(d->deviceId) : nullptr;
        if (!dev || dev->label != label) continue;
        if (action == "open") {
            activateRow(GTK_LIST_BOX_ROW(c), false);
            return true;
        }
        menuKey_ = d->key;
        runRowAction(action);
        return true;
    }
    return false;
}

void PlacesPanel::runRowAction(const std::string &action)
{
    RowData *d = nullptr;
    for (GtkWidget *c = gtk_widget_get_first_child(list_); c; c = gtk_widget_get_next_sibling(c))
        if (GTK_IS_LIST_BOX_ROW(c))
            if (RowData *r = row_data(GTK_LIST_BOX_ROW(c)); r && r->key == menuKey_) d = r;
    Settings &s = settings();
    if (action == "add") {
        Place p;
        p.uri = current_.empty() || is_virtual_uri(current_) ? file_uri(Ref<GFile>(g_file_new_for_path(g_get_home_dir())).get()) : current_;
        p.icon = Places::iconForUri(p.uri);
        p.label = basename_of(display_location(p.uri));
        edit_place_dialog(root_, p, true, [](const Place &np) { Places::instance().add(np); });
        return;
    }
    if (action == "sections") {
        show_sections_dialog(root_);
        return;
    }
    if (action == "show-all") {
        s.showHiddenPlaces = !s.showHiddenPlaces;
        s.save();
        notify_settings_changed();
        return;
    }
    if (!d) return;
    std::string uri = d->uri;
    std::string id = d->deviceId;
    int index = d->placeIndex;
    std::string sectionTitle = d->section;
    if (action == "open-new-tab" && onOpenInNewTab) onOpenInNewTab(uri);
    else if (action == "open-new-window" && onOpenInNewWindow) onOpenInNewWindow(uri);
    else if (action == "open-split" && onOpenInSplitView) onOpenInSplitView(uri);
    else if (action == "properties" && onProperties) onProperties(uri);
    else if (action == "empty-trash") {
        auto run = [] { FileJob::emptyTrash()->start(); };
        if (s.confirmEmptyTrash)
            ask(root_, _("Empty the trash?"), _("All items in the trash will be deleted permanently."), {_("Cancel"), _("Empty Trash")}, 1, 0,
                [run](int r) { if (r == 1) run(); });
        else run();
    } else if (action == "edit" && index >= 0) {
        edit_place_dialog(root_, Places::instance().list()[index], false, [index](const Place &np) { Places::instance().update(index, np); });
    } else if (action == "remove" && index >= 0) {
        Places::instance().remove(index);
    } else if (action == "hide" && index >= 0) {
        Places::instance().setHidden(index, !Places::instance().list()[index].hidden);
    } else if (action == "hide" && !id.empty()) {
        if (const Device *dev = DeviceManager::instance().find(id)) {
            auto it = std::find(s.hiddenDevices.begin(), s.hiddenDevices.end(), dev->key);
            if (it == s.hiddenDevices.end()) s.hiddenDevices.push_back(dev->key);
            else s.hiddenDevices.erase(it);
            s.save();
            notify_settings_changed();
        }
    } else if (action == "hide-section") {
        for (PlaceSection sec : {PlaceSection::Places, PlaceSection::Remote, PlaceSection::Recent, PlaceSection::Search, PlaceSection::Devices})
            if (sectionTitle == section_title(sec)) {
                auto it = std::find(s.hiddenPlaceSections.begin(), s.hiddenPlaceSections.end(), section_id(sec));
                if (it == s.hiddenPlaceSections.end()) s.hiddenPlaceSections.push_back(section_id(sec));
                else s.hiddenPlaceSections.erase(it);
            }
        s.save();
        notify_settings_changed();
    } else if (action == "mount") {
        mountDevice(id, false, false);
    } else if (action == "unmount" || action == "eject") {
        bool eject = action == "eject";
        auto done = [this, alive = std::weak_ptr<void>(life_), eject](bool ok, const std::string &r) {
            if (!alive.expired() && !ok && onError) onError(printf_str(eject ? _("Could not safely remove the device: %s") : _("Could not unmount the device: %s"), r.c_str()));
        };
        // Leave the device first if a view shows it.
        const Device *inside = DeviceManager::instance().forUri(current_);
        if (!uri.empty() && inside && inside->id == id && onNavigate) onNavigate(settings().homeUrl);
        if (eject) DeviceManager::instance().eject(id, done);
        else DeviceManager::instance().unmount(id, done);
    }
}

} // namespace beluga
