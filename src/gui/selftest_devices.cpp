// SPDX-License-Identifier: GPL-2.0-or-later
#include "selftest_devices.hpp"

#include "devices.hpp"
#include "locationbar.hpp"
#include "mainwindow.hpp"
#include "placespanel.hpp"
#include "settings.hpp"
#include "util.hpp"
#include "view.hpp"
#include "viewcontainer.hpp"

#include <gtk/gtk.h>

#include <algorithm>
#include <csignal>
#include <cstring>
#include <map>
#include <vector>

namespace beluga {
namespace selftest {

namespace {

// ---- a stand-in for UDisks2 -------------------------------------------------------------

const char *kName = "org.freedesktop.UDisks2";
const char *kRoot = "/org/freedesktop/UDisks2";
const char *kBlock = "org.freedesktop.UDisks2.Block";
const char *kFs = "org.freedesktop.UDisks2.Filesystem";
const char *kDrive = "org.freedesktop.UDisks2.Drive";
const char *kEncrypted = "org.freedesktop.UDisks2.Encrypted";
const char *kManager = "org.freedesktop.DBus.ObjectManager";

const char *kXml = R"(<node>
 <interface name='org.freedesktop.DBus.ObjectManager'>
  <method name='GetManagedObjects'><arg type='a{oa{sa{sv}}}' direction='out'/></method>
  <signal name='InterfacesAdded'><arg type='o'/><arg type='a{sa{sv}}'/></signal>
  <signal name='InterfacesRemoved'><arg type='o'/><arg type='as'/></signal>
 </interface>
 <interface name='org.freedesktop.UDisks2.Filesystem'>
  <method name='Mount'><arg type='a{sv}' direction='in'/><arg type='s' direction='out'/></method>
  <method name='Unmount'><arg type='a{sv}' direction='in'/></method>
 </interface>
 <interface name='org.freedesktop.UDisks2.Encrypted'>
  <method name='Unlock'><arg type='s' direction='in'/><arg type='a{sv}' direction='in'/><arg type='o' direction='out'/></method>
  <method name='Lock'><arg type='a{sv}' direction='in'/></method>
 </interface>
 <interface name='org.freedesktop.UDisks2.Drive'>
  <method name='Eject'><arg type='a{sv}' direction='in'/></method>
  <method name='PowerOff'><arg type='a{sv}' direction='in'/></method>
 </interface>
</node>)";

using Props = std::map<std::string, GVariant *>;   // owned references
using Ifaces = std::map<std::string, Props>;

struct FakeUDisks {
    GDBusConnection *conn = nullptr;
    GDBusNodeInfo *info = nullptr;
    GPid daemon = 0;
    std::string mediaDir;
    std::map<std::string, Ifaces> objects;
    std::map<std::string, std::vector<guint>> registrations;
    std::vector<std::string> calls;   // "Mount sdc1", …

    static std::string leaf(const std::string &path) { return path.substr(path.rfind('/') + 1); }

    static GVariant *props_variant(const Props &props)
    {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        for (auto &[k, v] : props) g_variant_builder_add(&b, "{sv}", k.c_str(), v);
        return g_variant_builder_end(&b);
    }

    static GVariant *ifaces_variant(const Ifaces &ifaces)
    {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sa{sv}}"));
        for (auto &[name, props] : ifaces) g_variant_builder_add(&b, "{s@a{sv}}", name.c_str(), props_variant(props));
        return g_variant_builder_end(&b);
    }

    static void method(GDBusConnection *, const char *, const char *path, const char *interface, const char *name, GVariant *params,
                       GDBusMethodInvocation *inv, gpointer data)
    {
        static_cast<FakeUDisks *>(data)->handle(path, interface, name, params, inv);
    }

    void handle(const std::string &path, const std::string &interface, const std::string &name, GVariant *params, GDBusMethodInvocation *inv)
    {
        if (interface == kManager) {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
            for (auto &[p, ifaces] : objects) g_variant_builder_add(&b, "{o@a{sa{sv}}}", p.c_str(), ifaces_variant(ifaces));
            g_dbus_method_invocation_return_value(inv, g_variant_new("(a{oa{sa{sv}}})", &b));
            return;
        }
        calls.push_back(name + " " + leaf(path));
        if (!objects.count(path)) {
            g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownObject", "No such object");
            return;
        }
        if (name == "Mount") {
            std::string label = str(g_variant_get_string(objects[path][kBlock]["IdLabel"], nullptr));
            std::string dir = mediaDir + "/" + (label.empty() ? leaf(path) : label);
            g_mkdir_with_parents((dir + "/Photos").c_str(), 0755);
            g_file_set_contents((dir + "/notes.txt").c_str(), "on the device", -1, nullptr);
            const char *dirs[] = {dir.c_str()};
            set(path, kFs, "MountPoints", g_variant_new_bytestring_array(dirs, 1));
            g_dbus_method_invocation_return_value(inv, g_variant_new("(s)", dir.c_str()));
        } else if (name == "Unmount") {
            set(path, kFs, "MountPoints", g_variant_new_bytestring_array(nullptr, 0));
            g_dbus_method_invocation_return_value(inv, nullptr);
        } else if (name == "Unlock") {
            const char *passphrase = nullptr;
            g_variant_get_child(params, 0, "&s", &passphrase);
            if (strcmp(passphrase, "secret")) {
                g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.UDisks2.Error.Failed",
                                                           "Failed to activate device: Operation not permitted");
                return;
            }
            std::string clear = std::string(kRoot) + "/block_devices/dm_2d0";
            add(clear, {{kBlock, block("/dev/dm-0", "filesystem", "ext4", "Vault", "/", 7ull << 30, false, path)},
                        {kFs, {{"MountPoints", g_variant_new_bytestring_array(nullptr, 0)}}}});
            set(path, kEncrypted, "CleartextDevice", g_variant_new_object_path(clear.c_str()));
            g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", clear.c_str()));
        } else if (name == "Lock") {
            std::string clear = g_variant_get_string(objects[path][kEncrypted]["CleartextDevice"], nullptr);
            if (clear != "/") remove(clear);
            set(path, kEncrypted, "CleartextDevice", g_variant_new_object_path("/"));
            g_dbus_method_invocation_return_value(inv, nullptr);
        } else if (name == "Eject") {
            g_dbus_method_invocation_return_value(inv, nullptr);
        } else if (name == "PowerOff") {
            // The drive and everything on it disappears, as when a stick is pulled out.
            std::vector<std::string> gone;
            for (auto &[p, ifaces] : objects) {
                auto b = ifaces.find(kBlock);
                if (b != ifaces.end() && path == g_variant_get_string(b->second.at("Drive"), nullptr)) gone.push_back(p);
            }
            g_dbus_method_invocation_return_value(inv, nullptr);
            for (auto &p : gone) remove(p);
            remove(path);
        }
    }

    static Props block(const char *device, const char *usage, const char *type, const char *label, const std::string &drive, guint64 size,
                       bool system, const std::string &backing = "/")
    {
        return {{"Device", g_variant_new_bytestring(device)},
                {"IdUsage", g_variant_new_string(usage)},
                {"IdType", g_variant_new_string(type)},
                {"IdLabel", g_variant_new_string(label)},
                {"IdUUID", g_variant_new_string(*usage ? (std::string("uuid-") + device).c_str() : "")},
                {"HintName", g_variant_new_string("")},
                {"HintIconName", g_variant_new_string("")},
                {"HintIgnore", g_variant_new_boolean(FALSE)},
                {"HintSystem", g_variant_new_boolean(system)},
                {"Size", g_variant_new_uint64(size)},
                {"Drive", g_variant_new_object_path(drive.c_str())},
                {"CryptoBackingDevice", g_variant_new_object_path(backing.c_str())}};
    }

    static Props drive(bool usb)
    {
        return {{"Removable", g_variant_new_boolean(usb)},
                {"MediaRemovable", g_variant_new_boolean(usb)},
                {"Ejectable", g_variant_new_boolean(usb)},
                {"CanPowerOff", g_variant_new_boolean(usb)},
                {"Optical", g_variant_new_boolean(FALSE)},
                {"ConnectionBus", g_variant_new_string(usb ? "usb" : "")}};
    }

    void registerInterface(const std::string &path, const std::string &interface)
    {
        static const GDBusInterfaceVTable vtable = {method, nullptr, nullptr, {}};
        if (GDBusInterfaceInfo *ii = g_dbus_node_info_lookup_interface(info, interface.c_str()))
            if (guint id = g_dbus_connection_register_object(conn, path.c_str(), ii, &vtable, this, nullptr, nullptr))
                registrations[path].push_back(id);
    }

    // A new object, or more interfaces on one that exists (UDisks2 adds the file system after probing).
    void add(const std::string &path, Ifaces ifaces)
    {
        for (auto &[name, props] : ifaces) {
            for (auto &[k, v] : props) g_variant_ref_sink(v);
            objects[path][name] = props;
            registerInterface(path, name);
        }
        g_dbus_connection_emit_signal(conn, nullptr, kRoot, kManager, "InterfacesAdded",
                                      g_variant_new("(o@a{sa{sv}})", path.c_str(), ifaces_variant(ifaces)), nullptr);
    }

    void remove(const std::string &path)
    {
        auto it = objects.find(path);
        if (it == objects.end()) return;
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
        for (auto &[name, props] : it->second) {
            g_variant_builder_add(&b, "s", name.c_str());
            for (auto &[k, v] : props) g_variant_unref(v);
        }
        objects.erase(it);
        for (guint id : registrations[path]) g_dbus_connection_unregister_object(conn, id);
        registrations.erase(path);
        g_dbus_connection_emit_signal(conn, nullptr, kRoot, kManager, "InterfacesRemoved", g_variant_new("(oas)", path.c_str(), &b), nullptr);
    }

    void set(const std::string &path, const char *interface, const char *name, GVariant *value)
    {
        GVariant *&slot = objects[path][interface][name];
        if (slot) g_variant_unref(slot);
        slot = g_variant_ref_sink(value);
        GVariantBuilder changed, invalidated;
        g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_init(&invalidated, G_VARIANT_TYPE("as"));
        g_variant_builder_add(&changed, "{sv}", name, value);
        g_dbus_connection_emit_signal(conn, nullptr, path.c_str(), "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                      g_variant_new("(sa{sv}as)", interface, &changed, &invalidated), nullptr);
    }

    bool called(const std::string &call) const { return std::find(calls.begin(), calls.end(), call) != calls.end(); }

    bool start(const std::string &root)
    {
        mediaDir = root + "/media";
        const char *argv[] = {"dbus-daemon", "--session", "--nofork", "--nopidfile", "--print-address=1", nullptr};
        int out = -1;
        if (!g_spawn_async_with_pipes(nullptr, const_cast<char **>(argv), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, &daemon, nullptr,
                                      &out, nullptr, nullptr))
            return false;
        GIOChannel *ch = g_io_channel_unix_new(out);
        char *line = nullptr;
        g_io_channel_read_line(ch, &line, nullptr, nullptr, nullptr);
        g_io_channel_unref(ch);   // the pipe stays open: the daemon writes nothing more
        std::string address = trim(str(line));
        g_free(line);
        if (address.empty()) return false;
        g_setenv("DBUS_SYSTEM_BUS_ADDRESS", address.c_str(), TRUE);
        conn = g_dbus_connection_new_for_address_sync(
            address.c_str(), GDBusConnectionFlags(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
            nullptr, nullptr, nullptr);
        if (!conn) return false;
        g_dbus_connection_set_exit_on_close(conn, FALSE);
        info = g_dbus_node_info_new_for_xml(kXml, nullptr);
        registerInterface(kRoot, kManager);
        GVariant *r = g_dbus_connection_call_sync(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                                                  g_variant_new("(su)", kName, 0u), nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr);
        if (!r) return false;
        g_variant_unref(r);
        return true;
    }

    void stop()
    {
        if (conn) g_dbus_connection_close_sync(conn, nullptr, nullptr);
        if (daemon > 0) {
            kill(daemon, SIGTERM);
            g_spawn_close_pid(daemon);
        }
        daemon = 0;
    }
};

FakeUDisks g_udisks;

std::string object(const char *kind, const char *name) { return std::string(kRoot) + "/" + kind + "/" + name; }

// ---- a stand-in volume monitor: a phone -----------------------------------------------

struct FakeVolume;

struct FakeMount {
    GObject parent;
    FakeVolume *volume;   // not owned
};
struct FakeMountClass {
    GObjectClass parent;
};
struct FakeVolume {
    GObject parent;
    char *name;
    char *activation;     // mtp://…
    char *folder;         // where the "phone" gets mounted
    FakeMount *mount;
    GVolumeMonitor *monitor;   // not owned
};
struct FakeVolumeClass {
    GObjectClass parent;
};
struct FakeMonitor {
    GVolumeMonitor parent;
    GList *volumes;
};
struct FakeMonitorClass {
    GVolumeMonitorClass parent;
};

void fake_mount_iface_init(GMountIface *iface);
void fake_volume_iface_init(GVolumeIface *iface);
G_DEFINE_TYPE_WITH_CODE(FakeMount, fake_mount, G_TYPE_OBJECT, G_IMPLEMENT_INTERFACE(G_TYPE_MOUNT, fake_mount_iface_init))
G_DEFINE_TYPE_WITH_CODE(FakeVolume, fake_volume, G_TYPE_OBJECT, G_IMPLEMENT_INTERFACE(G_TYPE_VOLUME, fake_volume_iface_init))
G_DEFINE_TYPE(FakeMonitor, fake_monitor, G_TYPE_VOLUME_MONITOR)

void fake_mount_init(FakeMount *) {}
void fake_mount_class_init(FakeMountClass *) {}
void fake_volume_init(FakeVolume *) {}
void fake_volume_class_init(FakeVolumeClass *) {}
void fake_monitor_init(FakeMonitor *) {}

FakeVolume *volume_of(gpointer mount) { return reinterpret_cast<FakeMount *>(mount)->volume; }
FakeVolume *as_volume(gpointer v) { return reinterpret_cast<FakeVolume *>(v); }

void fake_mount_iface_init(GMountIface *iface)
{
    iface->get_root = [](GMount *m) { return g_file_new_for_path(volume_of(m)->folder); };
    iface->get_name = [](GMount *m) { return g_strdup(volume_of(m)->name); };
    iface->get_icon = [](GMount *) { return g_themed_icon_new_with_default_fallbacks("phone"); };
    iface->get_uuid = [](GMount *) -> char * { return nullptr; };
    iface->get_volume = [](GMount *m) { return G_VOLUME(g_object_ref(volume_of(m))); };
    iface->get_drive = [](GMount *) -> GDrive * { return nullptr; };
    iface->can_unmount = [](GMount *) -> gboolean { return TRUE; };
    iface->can_eject = [](GMount *) -> gboolean { return FALSE; };
    iface->unmount_with_operation = [](GMount *m, GMountUnmountFlags, GMountOperation *, GCancellable *c, GAsyncReadyCallback cb, gpointer d) {
        FakeVolume *v = volume_of(m);
        GTask *task = g_task_new(m, c, cb, d);
        if (v->mount == reinterpret_cast<FakeMount *>(m)) {
            v->mount = nullptr;
            g_signal_emit_by_name(v->monitor, "mount-removed", m);
            g_signal_emit_by_name(v->monitor, "volume-changed", v);
            g_object_unref(m);   // the volume's reference; the task holds its own
        }
        g_task_return_boolean(task, TRUE);
        g_object_unref(task);
    };
    iface->unmount_with_operation_finish = [](GMount *, GAsyncResult *res, GError **err) -> gboolean {
        return g_task_propagate_boolean(G_TASK(res), err);
    };
}

void fake_volume_iface_init(GVolumeIface *iface)
{
    iface->get_name = [](GVolume *v) { return g_strdup(as_volume(v)->name); };
    iface->get_icon = [](GVolume *) { return g_themed_icon_new_with_default_fallbacks("phone"); };
    iface->get_uuid = [](GVolume *) -> char * { return nullptr; };
    iface->get_drive = [](GVolume *) -> GDrive * { return nullptr; };
    iface->get_mount = [](GVolume *v) -> GMount * {
        return as_volume(v)->mount ? G_MOUNT(g_object_ref(as_volume(v)->mount)) : nullptr;
    };
    iface->can_mount = [](GVolume *) -> gboolean { return TRUE; };
    iface->can_eject = [](GVolume *) -> gboolean { return FALSE; };
    iface->should_automount = [](GVolume *) -> gboolean { return FALSE; };
    iface->get_identifier = [](GVolume *, const char *kind) -> char * {
        return !strcmp(kind, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE) ? g_strdup("/dev/bus/usb/001/007") : nullptr;
    };
    iface->enumerate_identifiers = [](GVolume *) -> char ** { return g_new0(char *, 1); };
    iface->get_activation_root = [](GVolume *v) { return g_file_new_for_uri(as_volume(v)->activation); };
    iface->mount_fn = [](GVolume *gv, GMountMountFlags, GMountOperation *, GCancellable *c, GAsyncReadyCallback cb, gpointer d) {
        FakeVolume *v = as_volume(gv);
        GTask *task = g_task_new(gv, c, cb, d);
        if (!v->mount) {
            v->mount = reinterpret_cast<FakeMount *>(g_object_new(fake_mount_get_type(), nullptr));
            v->mount->volume = v;
            g_signal_emit_by_name(v->monitor, "mount-added", v->mount);
            g_signal_emit_by_name(v->monitor, "volume-changed", v);
        }
        g_task_return_boolean(task, TRUE);
        g_object_unref(task);
    };
    iface->mount_finish = [](GVolume *, GAsyncResult *res, GError **err) -> gboolean { return g_task_propagate_boolean(G_TASK(res), err); };
}

void fake_monitor_class_init(FakeMonitorClass *klass)
{
    GVolumeMonitorClass *c = G_VOLUME_MONITOR_CLASS(klass);
    c->get_volumes = [](GVolumeMonitor *m) { GList *out = g_list_copy(reinterpret_cast<FakeMonitor *>(m)->volumes);
        for (GList *l = out; l; l = l->next) g_object_ref(l->data);
        return out; };
    c->get_mounts = [](GVolumeMonitor *m) {
        GList *out = nullptr;
        for (GList *l = reinterpret_cast<FakeMonitor *>(m)->volumes; l; l = l->next)
            if (as_volume(l->data)->mount) out = g_list_prepend(out, g_object_ref(as_volume(l->data)->mount));
        return out;
    };
    c->get_connected_drives = [](GVolumeMonitor *) -> GList * { return nullptr; };
    c->get_volume_for_uuid = [](GVolumeMonitor *, const char *) -> GVolume * { return nullptr; };
    c->get_mount_for_uuid = [](GVolumeMonitor *, const char *) -> GMount * { return nullptr; };
}

FakeMonitor *g_monitor = nullptr;

FakeVolume *plug_phone(const char *name, const char *activation, const std::string &folder)
{
    auto *v = as_volume(g_object_new(fake_volume_get_type(), nullptr));
    v->name = g_strdup(name);
    v->activation = g_strdup(activation);
    v->folder = g_strdup(folder.c_str());
    v->monitor = G_VOLUME_MONITOR(g_monitor);
    g_monitor->volumes = g_list_append(g_monitor->volumes, v);
    g_signal_emit_by_name(g_monitor, "volume-added", v);
    return v;
}

void unplug_phone(FakeVolume *v)
{
    g_monitor->volumes = g_list_remove(g_monitor->volumes, v);
    if (v->mount) {
        FakeMount *m = v->mount;
        v->mount = nullptr;
        g_signal_emit_by_name(g_monitor, "mount-removed", m);
        g_object_unref(m);
    }
    g_signal_emit_by_name(g_monitor, "volume-removed", v);
    g_object_unref(v);   // leaks its strings; the test ends soon
}

bool has(const std::vector<std::string> &v, const std::string &s) { return std::find(v.begin(), v.end(), s) != v.end(); }

GtkWindow *window_titled(const char *title)
{
    GtkWindow *found = nullptr;
    GList *tops = gtk_window_list_toplevels();
    for (GList *l = tops; l; l = l->next)
        if (!found && !g_strcmp0(gtk_window_get_title(GTK_WINDOW(l->data)), title)) found = GTK_WINDOW(l->data);
    g_list_free(tops);
    return found;
}

} // namespace

bool devices_start(const std::string &root)
{
    if (!g_udisks.start(root)) return false;
    // An internal disk that is mounted, as on every computer.
    std::string data = g_udisks.mediaDir + "/Data";
    g_mkdir_with_parents(data.c_str(), 0755);
    const char *dirs[] = {data.c_str()};
    std::string drive = object("drives", "Internal_Disk");
    g_udisks.add(drive, {{kDrive, FakeUDisks::drive(false)}});
    g_udisks.add(object("block_devices", "sda1"),
                 {{kBlock, FakeUDisks::block("/dev/sda1", "filesystem", "ext4", "Data", drive, 500ull << 30, true)},
                  {kFs, {{"MountPoints", g_variant_new_bytestring_array(dirs, 1)}}}});
    g_monitor = reinterpret_cast<FakeMonitor *>(g_object_new(fake_monitor_get_type(), nullptr));
    DeviceManager::instance().setVolumeMonitor(G_VOLUME_MONITOR(g_monitor));
    return true;
}

void devices_stop() { g_udisks.stop(); }

void devices_tests(MainWindow *w, const Check &check, const std::function<void(int)> &wait_ms,
                   const std::function<void(const std::string &)> &shot)
{
    PlacesPanel *places = w->placesPanel();
    DeviceManager &dm = DeviceManager::instance();
    auto labels = [&] { return places->deviceLabels(); };
    auto crumbs = [&] { return w->activeContainer()->locationBar()->crumbLabels(); };

    bool fullPath = settings().showFullPath;
    settings().showFullPath = false;
    check(has(labels(), "Data"), "devices: the internal disk is listed");
    const Device *dataDev = dm.forUri(file_uri(Ref<GFile>(g_file_new_for_path((g_udisks.mediaDir + "/Data/x").c_str())).get()));
    check(dataDev && dataDev->label == "Data", "devices: a folder on a disk belongs to that disk");
    check(!dm.forUri(file_uri(Ref<GFile>(g_file_new_for_path((g_udisks.mediaDir + "/Data2").c_str())).get())),
          "devices: a folder beside the disk does not");

    // A USB stick is plugged in while Beluga runs. UDisks2 announces the drive and the bare block
    // devices first; what is on them (the file system) follows after probing.
    std::string stickDrive = object("drives", "Fake_Stick"), sdc1 = object("block_devices", "sdc1");
    g_udisks.add(stickDrive, {{kDrive, FakeUDisks::drive(true)}});
    g_udisks.add(object("block_devices", "sdc"), {{kBlock, FakeUDisks::block("/dev/sdc", "", "", "", stickDrive, 16ull << 30, false)}});
    g_udisks.add(sdc1, {{kBlock, FakeUDisks::block("/dev/sdc1", "", "", "", stickDrive, 16ull << 30, false)}});
    wait_ms(400);
    check(!has(labels(), "STICK"), "devices: a stick without a known file system is not listed yet");
    g_udisks.set(sdc1, kBlock, "IdUsage", g_variant_new_string("filesystem"));
    g_udisks.set(sdc1, kBlock, "IdType", g_variant_new_string("vfat"));
    g_udisks.set(sdc1, kBlock, "IdLabel", g_variant_new_string("STICK"));
    g_udisks.add(sdc1, {{kFs, {{"MountPoints", g_variant_new_bytestring_array(nullptr, 0)}}}});
    wait_ms(600);
    check(has(labels(), "STICK"), "devices: a USB stick plugged in later shows up");
    const Device *stick = dm.find(sdc1);
    check(stick && stick->removable && stick->uri.empty() && stick->canPowerOff, "devices: the stick is removable and not mounted");

    check(places->runDeviceAction("STICK", "open"), "devices: the stick can be clicked");
    wait_ms(1200);
    std::string stickUri = file_uri(Ref<GFile>(g_file_new_for_path((g_udisks.mediaDir + "/STICK").c_str())).get());
    check(g_udisks.called("Mount sdc1") && w->activeView()->location() == stickUri, "devices: clicking the stick mounts and opens it");
    check(!crumbs().empty() && crumbs()[0] == "STICK", "devices: the path starts with the device's name");
    check(w->activeContainer()->title() == "STICK", "devices: the tab is named after the device");
    w->activeContainer()->navigate(stickUri + "/Photos");
    wait_ms(800);
    auto c = crumbs();
    check(c.size() == 2 && c[0] == "STICK" && c[1] == "Photos", "devices: folders on the device follow its name");
    shot("17-device");

    check(places->runDeviceAction("STICK", "eject"), "devices: Safely Remove");
    wait_ms(1200);
    check(g_udisks.called("Unmount sdc1") && g_udisks.called("Eject Fake_Stick") && g_udisks.called("PowerOff Fake_Stick"),
          "devices: Safely Remove unmounts, ejects and powers off");
    check(!has(labels(), "STICK"), "devices: the removed stick is gone from the list");
    check(!starts_with(w->activeView()->location(), stickUri), "devices: the view left the removed device");

    // An encrypted (LUKS) partition.
    std::string sdd1 = object("block_devices", "sdd1"), vaultDrive = object("drives", "Fake_Vault");
    g_udisks.add(vaultDrive, {{kDrive, FakeUDisks::drive(true)}});
    g_udisks.add(sdd1, {{kBlock, FakeUDisks::block("/dev/sdd1", "crypto", "crypto_LUKS", "", vaultDrive, 8ull << 30, false)},
                        {kEncrypted, {{"CleartextDevice", g_variant_new_object_path("/")}}}});
    wait_ms(600);
    const Device *vault = dm.find(sdd1);
    check(vault && vault->locked && has(labels(), vault->label), "devices: a locked encrypted volume is listed");
    std::string lockedLabel = vault ? vault->label : "";
    places->runDeviceAction(lockedLabel, "open");
    wait_ms(400);
    GtkWindow *prompt = window_titled(_("Unlock"));
    check(prompt != nullptr, "devices: clicking an encrypted volume asks for the passphrase");
    if (prompt) gtk_window_destroy(prompt);
    int answers = 0;
    bool wrongOk = true, rightOk = false;
    std::string wrongMessage, vaultUri;
    dm.unlock(sdd1, "wrong", [&](bool ok, const std::string &r) { answers++; wrongOk = ok; wrongMessage = r; });
    wait_ms(500);
    check(answers == 1 && !wrongOk && !wrongMessage.empty(), "devices: a wrong passphrase is reported");
    dm.unlock(sdd1, "secret", [&](bool ok, const std::string &r) { answers++; rightOk = ok; vaultUri = r; });
    wait_ms(800);
    check(answers == 2 && rightOk && vaultUri == file_uri(Ref<GFile>(g_file_new_for_path((g_udisks.mediaDir + "/Vault").c_str())).get()),
          "devices: the right passphrase unlocks and mounts the volume");
    const Device *open = dm.forUri(vaultUri);
    check(open && open->label == "Vault" && open->removable && !dm.find(sdd1) && has(labels(), "Vault") && !has(labels(), lockedLabel),
          "devices: the unlocked volume replaces the locked one");
    places->runDeviceAction("Vault", "unmount");
    wait_ms(800);
    check(g_udisks.called("Unmount dm_2d0") && g_udisks.called("Lock sdd1") && dm.find(sdd1) && dm.find(sdd1)->locked,
          "devices: unmounting locks the volume again");

    // A phone (MTP): no block device; it comes from the volume monitor.
    std::string phoneDir = g_udisks.mediaDir + "/phone";
    g_mkdir_with_parents((phoneDir + "/Internal storage/DCIM").c_str(), 0755);
    FakeVolume *phone = plug_phone("Pixel 8", "mtp://Google_Pixel_8_1234/", phoneDir);
    wait_ms(600);
    check(has(labels(), "Pixel 8"), "devices: a phone plugged in shows up like a drive");
    places->runDeviceAction("Pixel 8", "open");
    wait_ms(1200);
    std::string phoneUri = file_uri(Ref<GFile>(g_file_new_for_path(phoneDir.c_str())).get());
    check(w->activeView()->location() == phoneUri, "devices: clicking the phone mounts and opens it");
    w->activeContainer()->navigate(phoneUri + "/Internal%20storage");
    wait_ms(800);
    c = crumbs();
    check(c.size() == 2 && c[0] == "Pixel 8" && c[1] == "Internal storage", "devices: the phone's folders follow its name");
    // Its stable folder: a link named after the phone, shown as the path and understood when typed.
    auto device = [&](const char *label) {
        const Device *found = nullptr;
        for (auto &d : dm.devices())
            if (d.label == label) found = &d;
        return found;
    };
    auto link_target = [](const std::string &link) { return take(g_file_read_link(link.c_str(), nullptr)); };
    std::string stable = device_alias_dir() + "/Pixel_8";
    const Device *pd = device("Pixel 8");
    check(pd && pd->aliasPath == stable && link_target(stable) == phoneDir, "devices: a mounted phone gets a stable folder named after it");
    check(display_location(phoneUri + "/Internal%20storage") == stable + "/Internal storage", "devices: the stable folder is the path shown");
    check(file_uri(Ref<GFile>(file_for_input(stable + "/Internal storage/DCIM", nullptr)).get()) == phoneUri + "/Internal%20storage/DCIM",
          "devices: a typed stable path leads to the phone");
    w->activeContainer()->navigate(file_uri(Ref<GFile>(g_file_new_for_path((stable + "/Internal storage/DCIM").c_str())).get()));
    wait_ms(800);
    check(w->activeView()->location() == phoneUri + "/Internal%20storage/DCIM", "devices: opening the stable folder opens the phone itself");
    places->runDeviceAction("Pixel 8", "unmount");
    wait_ms(800);
    pd = device("Pixel 8");
    check(pd && pd->uri.empty() && !starts_with(w->activeView()->location(), phoneUri), "devices: the phone can be unmounted; the view leaves it");
    check(!g_file_test(stable.c_str(), G_FILE_TEST_IS_SYMLINK), "devices: the stable folder goes away with the mount");
    unplug_phone(phone);
    wait_ms(600);
    check(!has(labels(), "Pixel 8"), "devices: the unplugged phone is gone");
    // It comes back under another address (as gvfs names it) and mounted elsewhere: the same stable folder.
    std::string phoneDir2 = g_udisks.mediaDir + "/phone-again";
    g_mkdir_with_parents((phoneDir2 + "/Internal storage").c_str(), 0755);
    phone = plug_phone("Pixel 8", "mtp://Google_Pixel_8_9999/", phoneDir2);
    wait_ms(600);
    places->runDeviceAction("Pixel 8", "open");
    wait_ms(1000);
    pd = device("Pixel 8");
    check(pd && pd->aliasPath == stable && link_target(stable) == phoneDir2, "devices: a phone that reconnects keeps its stable folder");
    // A second phone of the same kind at the same time gets its own.
    std::string phoneDir3 = g_udisks.mediaDir + "/phone-two";
    g_mkdir_with_parents(phoneDir3.c_str(), 0755);
    FakeVolume *second = plug_phone("Pixel 8", "mtp://Google_Pixel_8_5555/", phoneDir3);
    wait_ms(600);
    std::vector<std::string> aliases;
    for (auto &d : dm.devices())
        if (d.label == "Pixel 8") aliases.push_back(d.alias);
    std::sort(aliases.begin(), aliases.end());
    check(aliases == std::vector<std::string>{"Pixel_8", "Pixel_8-2"}, "devices: two phones of a kind get two stable folders");
    check(device_alias_name("Téléphone (work) ") == "T_l_phone_work" && device_alias_name("..") == "device", "devices: stable folder names are plain");
    unplug_phone(second);
    w->activeContainer()->navigate(file_uri(Ref<GFile>(g_file_new_for_path(g_udisks.mediaDir.c_str())).get()));
    places->runDeviceAction("Pixel 8", "unmount");
    wait_ms(600);
    unplug_phone(phone);
    wait_ms(600);
    check(!has(labels(), "Pixel 8") && !g_file_test(stable.c_str(), G_FILE_TEST_IS_SYMLINK), "devices: nothing is left of the phones");

    // Hiding a device, as Dolphin can.
    places->runDeviceAction("Data", "hide");
    wait_ms(300);
    check(!has(labels(), "Data") && settings().hiddenDevices.size() == 1, "devices: a device can be hidden");
    settings().hiddenDevices.clear();
    notify_settings_changed();
    wait_ms(300);
    check(has(labels(), "Data"), "devices: and shown again");

    // Automount (off by default): a device plugged in while Beluga runs is mounted once and shown in a new tab.
    std::string autoDrive = object("drives", "Fake_Auto"), sde1 = object("block_devices", "sde1");
    auto plug_auto = [&](const char *usage, const char *type, bool encrypted) {
        g_udisks.calls.clear();
        g_udisks.add(autoDrive, {{kDrive, FakeUDisks::drive(true)}});
        if (encrypted)
            g_udisks.add(sde1, {{kBlock, FakeUDisks::block("/dev/sde1", usage, type, "", autoDrive, 4ull << 30, false)},
                                {kEncrypted, {{"CleartextDevice", g_variant_new_object_path("/")}}}});
        else
            g_udisks.add(sde1, {{kBlock, FakeUDisks::block("/dev/sde1", usage, type, "AUTO", autoDrive, 4ull << 30, false)},
                                {kFs, {{"MountPoints", g_variant_new_bytestring_array(nullptr, 0)}}}});
        wait_ms(1500);
    };
    auto unplug_auto = [&] {
        g_udisks.remove(sde1);
        g_udisks.remove(autoDrive);
        wait_ms(600);
    };
    int tabs = w->tabCount();
    plug_auto("filesystem", "vfat", false);
    check(!g_udisks.called("Mount sde1") && w->tabCount() == tabs, "automount: off unless it is turned on");
    unplug_auto();
    settings().autoMount = true;
    plug_auto("filesystem", "vfat", false);
    const Device *autoDev = dm.find(sde1);
    check(g_udisks.called("Mount sde1") && autoDev && !autoDev->uri.empty() && w->tabCount() == tabs, "automount: a stick plugged in is mounted");
    g_udisks.calls.clear();
    places->runDeviceAction("AUTO", "unmount");
    wait_ms(1000);
    check(!g_udisks.called("Mount sde1"), "automount: what was unmounted by hand stays unmounted");
    unplug_auto();
    settings().autoMountOpen = true;
    plug_auto("filesystem", "vfat", false);
    std::string autoUri = file_uri(Ref<GFile>(g_file_new_for_path((g_udisks.mediaDir + "/AUTO").c_str())).get());
    check(w->tabCount() == tabs + 1 && w->activeView()->location() == autoUri, "automount: the device opens in a new tab");
    w->closeTab(w->tabCount() - 1, false);
    places->runDeviceAction("AUTO", "unmount");
    wait_ms(800);
    unplug_auto();
    plug_auto("crypto", "crypto_LUKS", true);
    check(!g_udisks.called("Unlock sde1") && !g_udisks.called("Mount sde1") && w->tabCount() == tabs, "automount: an encrypted device is left locked");
    unplug_auto();
    // Phones only when asked for.
    std::string autoPhoneDir = g_udisks.mediaDir + "/phone-auto";
    g_mkdir_with_parents(autoPhoneDir.c_str(), 0755);
    FakeVolume *autoPhone = plug_phone("Camera", "gphoto2://Fake_Camera/", autoPhoneDir);
    wait_ms(1000);
    const Device *cam = nullptr;
    for (auto &d : dm.devices())
        if (d.label == "Camera") cam = &d;
    bool phoneLeft = cam && cam->uri.empty();
    unplug_phone(autoPhone);
    wait_ms(500);
    settings().autoMountPhones = true;
    autoPhone = plug_phone("Camera", "gphoto2://Fake_Camera/", autoPhoneDir);
    wait_ms(1200);
    cam = nullptr;
    for (auto &d : dm.devices())
        if (d.label == "Camera") cam = &d;
    check(phoneLeft && cam && !cam->uri.empty() && w->tabCount() == tabs + 1, "automount: phones and cameras only when that is turned on");
    w->closeTab(w->tabCount() - 1, false);
    unplug_phone(autoPhone);
    settings().autoMount = settings().autoMountPhones = settings().autoMountOpen = false;
    wait_ms(500);
    settings().showFullPath = fullPath;
}

} // namespace selftest
} // namespace beluga
