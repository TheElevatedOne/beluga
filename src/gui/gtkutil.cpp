// SPDX-License-Identifier: GPL-2.0-or-later
#include "gtkutil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif
#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#endif

namespace beluga {

void use_window_class()
{
    static bool done = false;
    if (done) return;
    done = true;
#ifdef GDK_WINDOWING_X11
    // WM_CLASS is set when a window's surface is created; GTK uses the program name ("beluga") unless a class is
    // set here. The call is deprecated (X11 is on its way out) but still works.
    GdkDisplay *display = gdk_display_get_default();
    if (display && GDK_IS_X11_DISPLAY(display)) {
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        gdk_x11_display_set_program_class(display, kWindowClass);
        G_GNUC_END_IGNORE_DEPRECATIONS
    }
#endif
#ifdef GDK_WINDOWING_WAYLAND
    // GTK sends the application ID as the xdg_toplevel app_id when it creates the toplevel, which happens when a
    // window is mapped. An emission hook on GtkWidget::map (a run-first signal, so the hook runs after GtkWindow's
    // map handler) replaces it before the first frame is committed, for every window, including dialogs that
    // don't belong to the application.
    g_type_class_unref(g_type_class_ref(GTK_TYPE_WINDOW));
    g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0,
                               [](GSignalInvocationHint *, guint, const GValue *params, gpointer) -> gboolean {
                                   GObject *o = G_OBJECT(g_value_get_object(&params[0]));
                                   if (GTK_IS_WINDOW(o)) {
                                       GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(o));
                                       if (s && GDK_IS_WAYLAND_TOPLEVEL(s))
                                           gdk_wayland_toplevel_set_application_id(GDK_TOPLEVEL(s), kWindowClass);
                                   }
                                   return TRUE;   // keep the hook
                               },
                               nullptr, nullptr);
#endif
}

// ---- whole-window repaints -----------------------------------------------------------------------------------

} // namespace beluga

// A container for one child. Its snapshot runs whenever anything below it is redrawn (GTK re-collects the nodes of
// every ancestor), and adds a see-through node over the whole window that differs from the one of the frame before:
// GTK repaints where nodes differ, so it repaints everything.
struct BelugaRepaintBin {
    GtkWidget parent;
    gboolean flip;
};
struct BelugaRepaintBinClass {
    GtkWidgetClass parent;
};
G_DEFINE_TYPE(BelugaRepaintBin, beluga_repaint_bin, GTK_TYPE_WIDGET)

static void beluga_repaint_bin_init(BelugaRepaintBin *) {}

static void beluga_repaint_bin_class_init(BelugaRepaintBinClass *klass)
{
    auto *wc = GTK_WIDGET_CLASS(klass);
    wc->snapshot = [](GtkWidget *w, GtkSnapshot *s) {
        for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) gtk_widget_snapshot_child(w, c, s);
        auto *self = reinterpret_cast<BelugaRepaintBin *>(w);
        self->flip = !self->flip;
        GdkRGBA clear = {self->flip ? 1.0f : 0.0f, 0, 0, 0};
        graphene_rect_t r = GRAPHENE_RECT_INIT(0, 0, (float)gtk_widget_get_width(w), (float)gtk_widget_get_height(w));
        gtk_snapshot_append_color(s, &clear, &r);
    };
    G_OBJECT_CLASS(klass)->dispose = [](GObject *o) {
        while (GtkWidget *c = gtk_widget_get_first_child(GTK_WIDGET(o))) gtk_widget_unparent(c);
        G_OBJECT_CLASS(beluga_repaint_bin_parent_class)->dispose(o);
    };
    gtk_widget_class_set_layout_manager_type(wc, GTK_TYPE_BIN_LAYOUT);
}

namespace beluga {

void set_window_child(GtkWindow *win, GtkWidget *child)
{
    auto *bin = GTK_WIDGET(g_object_new(beluga_repaint_bin_get_type(), nullptr));
    gtk_widget_set_parent(child, bin);
    gtk_window_set_child(win, bin);
}

GtkWidget *window_child(GtkWindow *win)
{
    GtkWidget *c = gtk_window_get_child(win);
    return c && G_TYPE_CHECK_INSTANCE_TYPE(c, beluga_repaint_bin_get_type()) ? gtk_widget_get_first_child(c) : c;
}

// ---- action icons in the text colour ---------------------------------------------------------------------

} // namespace beluga

// A paintable that draws a one-colour icon in the colour GTK passes for symbolic icons (the widget's text colour,
// dimmed by the theme when the widget is disabled). The icon file is rendered once per size as a mask.
struct BelugaTintIcon {
    GObject parent;
    char *path;
    GdkTexture *mask;
    int maskPx;
    GWeakRef widget;   // for the scale factor
};
struct BelugaTintIconClass {
    GObjectClass parent;
};

static void tint_icon_snapshot_symbolic(GtkSymbolicPaintable *p, GdkSnapshot *snapshot, double width, double height,
                                        const GdkRGBA *colors, gsize nColors)
{
    auto *self = reinterpret_cast<BelugaTintIcon *>(p);
    int scale = 1;
    if (auto *w = static_cast<GtkWidget *>(g_weak_ref_get(&self->widget))) {
        scale = gtk_widget_get_scale_factor(w);
        g_object_unref(w);
    }
    int px = std::max(1, (int)std::ceil(std::max(width, height) * scale));
    if (!self->mask || self->maskPx != px) {
        g_clear_object(&self->mask);
        if (GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_size(self->path, px, px, nullptr)) {
            self->mask = beluga::texture_from_pixbuf(pb);
            g_object_unref(pb);
        }
        self->maskPx = px;
    }
    if (!self->mask) return;
    GdkRGBA fg = nColors > 0 ? colors[0] : GdkRGBA{0.5f, 0.5f, 0.5f, 1.0f};
    graphene_rect_t r = GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height);
    gtk_snapshot_push_mask(GTK_SNAPSHOT(snapshot), GSK_MASK_MODE_ALPHA);
    gtk_snapshot_append_texture(GTK_SNAPSHOT(snapshot), self->mask, &r);
    gtk_snapshot_pop(GTK_SNAPSHOT(snapshot));
    gtk_snapshot_append_color(GTK_SNAPSHOT(snapshot), &fg, &r);
    gtk_snapshot_pop(GTK_SNAPSHOT(snapshot));
}

static void tint_icon_snapshot(GdkPaintable *p, GdkSnapshot *snapshot, double width, double height)
{
    tint_icon_snapshot_symbolic(GTK_SYMBOLIC_PAINTABLE(p), snapshot, width, height, nullptr, 0);
}

static void tint_icon_paintable_init(GdkPaintableInterface *iface)
{
    iface->snapshot = tint_icon_snapshot;
    iface->get_intrinsic_width = [](GdkPaintable *) { return 16; };
    iface->get_intrinsic_height = [](GdkPaintable *) { return 16; };
}

static void tint_icon_symbolic_init(GtkSymbolicPaintableInterface *iface) { iface->snapshot_symbolic = tint_icon_snapshot_symbolic; }

G_DEFINE_TYPE_WITH_CODE(BelugaTintIcon, beluga_tint_icon, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(GDK_TYPE_PAINTABLE, tint_icon_paintable_init)
                        G_IMPLEMENT_INTERFACE(GTK_TYPE_SYMBOLIC_PAINTABLE, tint_icon_symbolic_init))

static void beluga_tint_icon_init(BelugaTintIcon *self) { g_weak_ref_init(&self->widget, nullptr); }

static void beluga_tint_icon_class_init(BelugaTintIconClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = [](GObject *o) {
        auto *self = reinterpret_cast<BelugaTintIcon *>(o);
        g_free(self->path);
        g_clear_object(&self->mask);
        g_weak_ref_clear(&self->widget);
        G_OBJECT_CLASS(beluga_tint_icon_parent_class)->finalize(o);
    };
}

namespace beluga {

namespace {

// The file of a one-colour KDE-style icon (its SVG carries the "ColorScheme-Text" stylesheet); "" for other icons.
std::string kde_monochrome_file(GtkIconPaintable *icon)
{
    GFile *f = gtk_icon_paintable_get_file(icon);
    if (!f) return {};
    char *path = g_file_get_path(f);
    g_object_unref(f);
    if (!path) return {};
    std::string p = path;
    g_free(path);
    if (!g_str_has_suffix(p.c_str(), ".svg") || g_str_has_suffix(p.c_str(), "-symbolic.svg")) return {};
    char head[2048];
    FILE *fp = fopen(p.c_str(), "r");
    if (!fp) return {};
    size_t n = fread(head, 1, sizeof head - 1, fp);
    fclose(fp);
    head[n] = 0;
    return strstr(head, "ColorScheme-Text") ? p : std::string();
}

void fill_action_image(GtkImage *img)
{
    auto *icon = G_ICON(g_object_get_data(G_OBJECT(img), "beluga-action-icon"));
    if (!icon) return;
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gtk_widget_get_display(GTK_WIDGET(img)));
    GtkIconPaintable *found = gtk_icon_theme_lookup_by_gicon(theme, icon, 16, 1, GTK_TEXT_DIR_NONE, GtkIconLookupFlags(0));
    std::string file = found ? kde_monochrome_file(found) : std::string();
    if (found) g_object_unref(found);
    if (file.empty()) {
        gtk_image_set_from_gicon(img, icon);
        return;
    }
    auto *tint = reinterpret_cast<BelugaTintIcon *>(g_object_new(beluga_tint_icon_get_type(), nullptr));
    tint->path = g_strdup(file.c_str());
    g_weak_ref_set(&tint->widget, img);
    gtk_image_set_from_paintable(img, GDK_PAINTABLE(tint));
    g_object_unref(tint);
}

} // namespace

GtkWidget *action_image(const char *const *names)
{
    GtkWidget *img = gtk_image_new();
    g_object_set_data_full(G_OBJECT(img), "beluga-action-icon", g_themed_icon_new_from_names((char **)names, -1), g_object_unref);
    fill_action_image(GTK_IMAGE(img));
    // Another icon theme: look the icon up again.
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gtk_widget_get_display(img));
    g_signal_connect_object(theme, "changed", G_CALLBACK(+[](GtkIconTheme *, gpointer image) { fill_action_image(GTK_IMAGE(image)); }),
                            img, GConnectFlags(0));
    return img;
}

GtkWidget *action_image(GIcon *icon)
{
    GtkWidget *img = gtk_image_new();
    g_object_set_data_full(G_OBJECT(img), "beluga-action-icon", g_object_ref(icon), g_object_unref);
    fill_action_image(GTK_IMAGE(img));
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gtk_widget_get_display(img));
    g_signal_connect_object(theme, "changed", G_CALLBACK(+[](GtkIconTheme *, gpointer image) { fill_action_image(GTK_IMAGE(image)); }),
                            img, GConnectFlags(0));
    return img;
}

GtkWidget *action_image(const char *name)
{
    const char *names[] = {name, nullptr};
    return action_image(names);
}

} // namespace beluga
