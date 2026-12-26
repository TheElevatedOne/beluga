// SPDX-License-Identifier: GPL-2.0-or-later
#include "devices.hpp"

#include "log.hpp"
#include "util.hpp"

#include <gio/gunixmounts.h>
#include <cerrno>
#include <unistd.h>
#include <map>
#include <set>
#include <mutex>
#include <atomic>

#include <algorithm>
#include <cstring>
#include <memory>

namespace beluga {

namespace {
const char *kBus = "org.freedesktop.UDisks2";
const char *kBlock = "org.freedesktop.UDisks2.Block";
const char *kFs = "org.freedesktop.UDisks2.Filesystem";
const char *kDrive = "org.freedesktop.UDisks2.Drive";
const char *kEncrypted = "org.freedesktop.UDisks2.Encrypted";

std::string prop_str(GDBusProxy *p, const char *name)
{
    GVariant *v = g_dbus_proxy_get_cached_property(p, name);
    if (!v) return {};
    std::string r;
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH))
        r = g_variant_get_string(v, nullptr);
    else if (g_variant_is_of_type(v, G_VARIANT_TYPE_BYTESTRING))
        r = g_variant_get_bytestring(v);
    g_variant_unref(v);
    return r;
}

bool prop_bool(GDBusProxy *p, const char *name)
{
    GVariant *v = g_dbus_proxy_get_cached_property(p, name);
    if (!v) return false;
    bool r = g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v);
    g_variant_unref(v);
    return r;
}

guint64 prop_u64(GDBusProxy *p, const char *name)
{
    GVariant *v = g_dbus_proxy_get_cached_property(p, name);
    if (!v) return 0;
    guint64 r = g_variant_is_of_type(v, G_VARIANT_TYPE_UINT64) ? g_variant_get_uint64(v) : 0;
    g_variant_unref(v);
    return r;
}

std::string first_mount_point(GDBusProxy *fs)
{
    GVariant *v = g_dbus_proxy_get_cached_property(fs, "MountPoints");
    if (!v) return {};
    std::string r;
    if (g_variant_is_of_type(v, G_VARIANT_TYPE("aay")) && g_variant_n_children(v) > 0) {
        GVariant *c = g_variant_get_child_value(v, 0);
        r = g_variant_get_bytestring(c);
        g_variant_unref(c);
    }
    g_variant_unref(v);
    return r;
}

bool has_path(const std::string &objectPath) { return !objectPath.empty() && objectPath != "/"; }

std::string path_uri(const std::string &path)
{
    if (path.empty()) return {};
    return take(g_filename_to_uri(path.c_str(), nullptr, nullptr));
}

// The names of a themed icon in GIO's own text form, so that the theme's fallbacks ("phone-apple-iphone", "phone") survive.
std::string icon_string(GIcon *icon, const char *fallback)
{
    if (icon && G_IS_THEMED_ICON(icon)) {
        std::string s = take(g_icon_to_string(icon));
        if (!s.empty()) return s;
    }
    return fallback;
}

// The same volume again after the monitor's list changed: its UUID, else where it is, else its name.
std::string volume_key(GVolume *v)
{
    std::string key = take(g_volume_get_uuid(v));
    if (key.empty()) {
        if (GFile *root = g_volume_get_activation_root(v)) {
            key = take(g_file_get_uri(root));
            g_object_unref(root);
        }
    }
    if (key.empty()) key = take(g_volume_get_identifier(v, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE));
    if (key.empty()) key = take(g_volume_get_name(v));
    return key;
}

bool network_fs(const char *type)
{
    static const char *types[] = {"nfs", "nfs4", "cifs", "smb3", "smbfs", "ceph", "9p", "virtiofs", "davfs", "afs", "ncpfs",
                                  "fuse.sshfs", "fuse.rclone", "fuse.davfs2", "fuse.curlftpfs", "fuse.s3fs", "fuse.cifs",
                                  "fuse.mergerfs", "fuse.gocryptfs", "fuse.cryfs", "fuse.encfs", "fuse.bindfs", "fuse.simple-mtpfs",
                                  "fuse.jmtpfs", "fuse.ifuse", "fuse.archivemount", "fuse.fuseiso"};
    for (const char *t : types)
        if (!strcmp(type, t)) return true;
    return false;
}

struct CallData {
    DeviceManager::Done done;
};

void call_done(GObject *src, GAsyncResult *res, gpointer data)
{
    auto *cd = static_cast<CallData *>(data);
    GError *err = nullptr;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    if (r) {
        std::string result;
        if (g_variant_is_of_type(r, G_VARIANT_TYPE_TUPLE) && g_variant_n_children(r) == 1) {
            GVariant *c = g_variant_get_child_value(r, 0);
            if (g_variant_is_of_type(c, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(c, G_VARIANT_TYPE_OBJECT_PATH))
                result = g_variant_get_string(c, nullptr);
            g_variant_unref(c);
        }
        g_variant_unref(r);
        if (cd->done) cd->done(true, result);
    } else {
        g_dbus_error_strip_remote_error(err);
        if (cd->done) cd->done(false, err->message);
        g_error_free(err);
    }
    delete cd;
}

GVariant *no_options()
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    return g_variant_new("(a{sv})", &b);
}
} // namespace

bool is_device_scheme(GFile *f)
{
    for (const char *s : {"mtp", "gphoto2", "afc", "cdda"})
        if (g_file_has_uri_scheme(f, s)) return true;
    return false;
}

// ---- stable device folders ----------------------------------------------------------------

namespace {

// What display_location() and typed paths look at; they run on worker threads too.
std::mutex g_aliasMutex;
std::vector<std::pair<std::string, std::string>> g_aliases;   // device root URI, stable path
std::atomic<bool> g_haveAliases{false};

void set_aliases(std::vector<std::pair<std::string, std::string>> list)
{
    std::lock_guard<std::mutex> lock(g_aliasMutex);
    g_haveAliases = !list.empty();
    g_aliases = std::move(list);
}

// "/dev/bus/usb/001/007" -> "usb:18d1:4ee1:<serial>" from sysfs; "" when it can't be told.
std::string usb_identity(const std::string &devicePath)
{
    unsigned bus = 0, dev = 0;
    if (sscanf(devicePath.c_str(), "/dev/bus/usb/%u/%u", &bus, &dev) != 2) return {};
    const char *base = "/sys/bus/usb/devices";
    GDir *dir = g_dir_open(base, 0, nullptr);
    if (!dir) return {};
    auto read = [&](const std::string &d, const char *attr) {
        char *text = nullptr;
        if (!g_file_get_contents((std::string(base) + "/" + d + "/" + attr).c_str(), &text, nullptr, nullptr)) return std::string();
        return trim(take(text));
    };
    std::string id;
    while (const char *name = g_dir_read_name(dir)) {
        if (strchr(name, ':')) continue;   // an interface, not a device
        std::string b = read(name, "busnum"), d = read(name, "devnum");
        if (b.empty() || d.empty() || (unsigned)atoi(b.c_str()) != bus || (unsigned)atoi(d.c_str()) != dev) continue;
        std::string vendor = read(name, "idVendor"), product = read(name, "idProduct"), serial = read(name, "serial");
        if (!vendor.empty() && !product.empty()) id = "usb:" + vendor + ":" + product + (serial.empty() ? "" : ":" + serial);
        break;
    }
    g_dir_close(dir);
    return id;
}

// ~/.config/beluga/devices.conf: which device has which name.
struct NameBook {
    std::map<std::string, std::string> byName;   // alias -> identity
    bool loaded = false;

    std::string path() const { return config_dir() + "/devices.conf"; }
    void load()
    {
        if (loaded) return;
        loaded = true;
        GKeyFile *kf = g_key_file_new();
        if (g_key_file_load_from_file(kf, path().c_str(), G_KEY_FILE_NONE, nullptr)) {
            char **keys = g_key_file_get_keys(kf, "Names", nullptr, nullptr);
            for (char **k = keys; k && *k; ++k) byName[*k] = take(g_key_file_get_string(kf, "Names", *k, nullptr));
            g_strfreev(keys);
        }
        g_key_file_free(kf);
    }
    void save() const
    {
        GKeyFile *kf = g_key_file_new();
        for (auto &[name, identity] : byName) g_key_file_set_string(kf, "Names", name.c_str(), identity.c_str());
        ensure_dir(config_dir());
        g_key_file_save_to_file(kf, path().c_str(), nullptr);
        g_key_file_free(kf);
    }
    // The name this device had before, if nothing plugged in has it now; else the first free one of
    // "Pixel_7", "Pixel_7-2", … (a phone that reports another serial each time gets its old name back this way).
    std::string pick(const std::string &identity, const std::string &base, const std::set<std::string> &inUse)
    {
        load();
        for (auto &[name, id] : byName)
            if (id == identity && !inUse.count(name)) return name;
        for (int n = 1;; ++n) {
            std::string name = n == 1 ? base : base + "-" + std::to_string(n);
            if (inUse.count(name)) continue;
            if (byName[name] != identity) {
                byName[name] = identity;
                save();
            }
            return name;
        }
    }
};

NameBook &name_book()
{
    static NameBook b;
    return b;
}

// link -> target, replaced in one step when it pointed elsewhere.
bool make_link(const std::string &link, const std::string &target)
{
    char buf[4096];
    ssize_t n = readlink(link.c_str(), buf, sizeof buf);
    if (n >= 0 && std::string(buf, (size_t)n) == target) return true;
    g_mkdir_with_parents(dirname_of(link).c_str(), 0700);
    std::string tmp = link + printf_str(".%d.tmp", (int)getpid());
    unlink(tmp.c_str());
    if (symlink(target.c_str(), tmp.c_str()) != 0) return false;
    if (rename(tmp.c_str(), link.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

} // namespace

std::string device_alias_dir()
{
    if (const char *dir = g_getenv("BELUGA_DEVICE_DIR")) return dir;   // tests
    return std::string(g_get_user_runtime_dir()) + "/beluga";
}

std::string device_alias_name(const std::string &label)
{
    std::string out;
    for (unsigned char c : label) {
        bool keep = g_ascii_isalnum(c) || c == '.' || c == '-';
        if (keep) out += (char)c;
        else if (!out.empty() && out.back() != '_') out += '_';   // runs of other characters become one _
    }
    while (!out.empty() && (out.back() == '_' || out.back() == '.')) out.pop_back();
    while (!out.empty() && out.front() == '.') out.erase(out.begin());
    return out.empty() ? "device" : out;
}

std::string device_alias_path(GFile *f)
{
    if (!f || !g_haveAliases) return {};
    std::lock_guard<std::mutex> lock(g_aliasMutex);
    for (auto &[rootUri, path] : g_aliases) {
        GFile *root = g_file_new_for_uri(rootUri.c_str());
        std::string found;
        if (g_file_equal(f, root)) found = path;
        else if (char *rel = g_file_get_relative_path(root, f)) found = path + "/" + take(rel);
        g_object_unref(root);
        if (!found.empty()) return found;
    }
    return {};
}

std::string device_alias_target(const std::string &pathIn)
{
    if (!g_haveAliases) return {};
    std::string p = pathIn;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    std::lock_guard<std::mutex> lock(g_aliasMutex);
    for (auto &[rootUri, path] : g_aliases) {
        if (p != path && !starts_with(p, path + "/")) continue;
        GFile *root = g_file_new_for_uri(rootUri.c_str());
        GFile *f = p == path ? G_FILE(g_object_ref(root)) : g_file_resolve_relative_path(root, p.c_str() + path.size() + 1);
        std::string uri = file_uri(f);
        g_object_unref(f);
        g_object_unref(root);
        return uri;
    }
    return {};
}

void DeviceManager::assignAliases(std::vector<Device> &out)
{
    std::set<std::string> present, inUse, links;
    for (auto &d : out)
        if (d.portable) present.insert(d.id);
    for (auto it = sessionNames_.begin(); it != sessionNames_.end();) it = present.count(it->first) ? std::next(it) : sessionNames_.erase(it);
    for (auto &[id, name] : sessionNames_) inUse.insert(name);
    std::vector<std::pair<std::string, std::string>> table;
    for (auto &d : out) {
        if (!d.portable) continue;
        auto known = sessionNames_.find(d.id);
        if (known == sessionNames_.end()) {
            std::string identity = usb_identity(d.devicePath);
            if (identity.empty()) identity = "label:" + d.label;
            std::string name = name_book().pick(identity, device_alias_name(d.label), inUse);
            BLOG_INFO("devices", "%s (%s) is %s", d.label.c_str(), identity.c_str(), name.c_str());
            known = sessionNames_.emplace(d.id, name).first;
            inUse.insert(name);
        }
        d.alias = known->second;
        d.key = "portable:" + d.alias;   // hiding it holds for the next connection too
        if (d.uri.empty() || d.linkTarget.empty()) continue;
        std::string link = device_alias_dir() + "/" + d.alias;
        if (!make_link(link, d.linkTarget)) {
            BLOG_ERROR("devices", "no link %s -> %s: %s", link.c_str(), d.linkTarget.c_str(), g_strerror(errno));
            continue;
        }
        d.aliasPath = link;
        links.insert(link);
        table.emplace_back(d.uri, link);
    }
    // Links of devices that are gone: the ones made here, and dead ones a Beluga that was killed left behind.
    for (auto &l : ownLinks_)
        if (!links.count(l)) unlink(l.c_str());
    ownLinks_ = links;
    if (GDir *dir = g_dir_open(device_alias_dir().c_str(), 0, nullptr)) {
        while (const char *name = g_dir_read_name(dir)) {
            std::string l = device_alias_dir() + "/" + name;
            if (!links.count(l) && g_file_test(l.c_str(), G_FILE_TEST_IS_SYMLINK) && !g_file_test(l.c_str(), G_FILE_TEST_EXISTS)) unlink(l.c_str());
        }
        g_dir_close(dir);
    }
    set_aliases(std::move(table));
}

DeviceManager &DeviceManager::instance()
{
    static DeviceManager m;
    return m;
}

void DeviceManager::setVolumeMonitor(GVolumeMonitor *monitor)
{
    if (monitor_) g_object_unref(monitor_);
    monitor_ = monitor ? G_VOLUME_MONITOR(g_object_ref(monitor)) : nullptr;
}

void DeviceManager::init()
{
    if (initialised_) return;
    initialised_ = true;
    // Swapped: the user data comes first, so one handler fits every signal signature.
    auto changed = G_CALLBACK(+[](gpointer d) { static_cast<DeviceManager *>(d)->scheduleRebuild(); });
    mounts_ = G_OBJECT(g_unix_mount_monitor_get());
    g_signal_connect_swapped(mounts_, "mounts-changed", changed, this);
    auto watch = [](DeviceManager *self) {
        auto volumesChanged = G_CALLBACK(+[](gpointer d) { static_cast<DeviceManager *>(d)->scheduleRebuild(); });
        for (const char *sig : {"volume-added", "volume-removed", "volume-changed", "mount-added", "mount-removed", "mount-changed"})
            g_signal_connect_swapped(self->monitor_, sig, volumesChanged, self);
    };
    if (monitor_) {
        watch(this);
    } else {
        // GIO asks every gvfs volume monitor for its list, which can start them: after the window is up.
        static void (*watchLater)(DeviceManager *) = watch;
        g_idle_add_full(G_PRIORITY_LOW, [](gpointer d) -> gboolean {
            auto *self = static_cast<DeviceManager *>(d);
            if (!self->monitor_) self->monitor_ = g_volume_monitor_get();
            watchLater(self);
            self->rebuild();
            return G_SOURCE_REMOVE;
        }, this, nullptr);
    }
    rebuild();
    g_dbus_object_manager_client_new_for_bus(G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_NONE, kBus,
                                             "/org/freedesktop/UDisks2", nullptr, nullptr, nullptr, nullptr,
                                             managerReady, this);
}

void DeviceManager::managerReady(GObject *, GAsyncResult *res, gpointer data)
{
    auto *self = static_cast<DeviceManager *>(data);
    GError *err = nullptr;
    self->mgr_ = g_dbus_object_manager_client_new_for_bus_finish(res, &err);
    self->ready_ = true;
    if (!self->mgr_) {
        BLOG_ERROR("devices", "UDisks2: %s", err->message);
        g_error_free(err);
        self->rebuild();
        return;
    }
    auto changed = G_CALLBACK(+[](gpointer d) { static_cast<DeviceManager *>(d)->scheduleRebuild(); });
    // notify::name-owner: UDisks2 started or stopped after Beluga did.
    for (const char *sig : {"object-added", "object-removed", "interface-added", "interface-removed",
                            "interface-proxy-properties-changed", "notify::name-owner"})
        g_signal_connect_swapped(self->mgr_, sig, changed, self);
    BLOG_INFO("devices", "UDisks2 %s", self->udisksRunning() ? "connected" : "is not running");
    self->rebuild();
}

bool DeviceManager::udisksRunning() const
{
    if (!mgr_) return false;
    char *owner = g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(mgr_));
    bool running = owner != nullptr;
    g_free(owner);
    return running;
}

void DeviceManager::scheduleRebuild()
{
    if (rebuildSource_) return;
    rebuildSource_ = g_timeout_add(150, [](gpointer d) -> gboolean {
        auto *self = static_cast<DeviceManager *>(d);
        self->rebuildSource_ = 0;
        self->rebuild();
        return G_SOURCE_REMOVE;
    }, this);
}

GDBusProxy *DeviceManager::iface(const std::string &objectPath, const char *name) const
{
    if (!mgr_ || !has_path(objectPath)) return nullptr;
    GDBusInterface *i = g_dbus_object_manager_get_interface(mgr_, objectPath.c_str(), name);
    return i ? G_DBUS_PROXY(i) : nullptr;   // caller unrefs
}

void DeviceManager::addBlockDevices(std::vector<Device> &out)
{
    GList *objects = g_dbus_object_manager_get_objects(mgr_);
    for (GList *o = objects; o; o = o->next) {
        GDBusObject *obj = G_DBUS_OBJECT(o->data);
        GDBusInterface *bi = g_dbus_object_get_interface(obj, kBlock);
        if (!bi) continue;
        GDBusInterface *fi = g_dbus_object_get_interface(obj, kFs);
        GDBusInterface *ei = g_dbus_object_get_interface(obj, kEncrypted);
        GDBusProxy *block = G_DBUS_PROXY(bi);
        std::string usage = prop_str(block, "IdUsage");
        bool filesystem = fi && usage == "filesystem";
        // An unlocked encrypted device shows as the volume inside it.
        bool locked = ei && usage == "crypto" && !has_path(prop_str(G_DBUS_PROXY(ei), "CleartextDevice"));
        if (!prop_bool(block, "HintIgnore") && (filesystem || locked)) {
            Device d;
            d.id = g_dbus_object_get_object_path(obj);
            d.devicePath = prop_str(block, "Device");
            d.fsType = prop_str(block, "IdType");
            d.size = prop_u64(block, "Size");
            d.locked = locked;
            if (filesystem) d.mountPath = first_mount_point(G_DBUS_PROXY(fi));
            d.uri = path_uri(d.mountPath);
            d.drive = prop_str(block, "Drive");
            d.key = prop_str(block, "IdUUID");
            bool system = prop_bool(block, "HintSystem");
            std::string label = prop_str(block, "IdLabel");
            if (label.empty()) label = prop_str(block, "HintName");
            d.icon = prop_str(block, "HintIconName");
            // The drive of an unlocked volume is the drive of the encrypted device under it.
            std::string backing = prop_str(block, "CryptoBackingDevice");
            if (has_path(backing)) {
                d.cryptoBacking = backing;
                if (GDBusProxy *bb = iface(backing, kBlock)) {
                    if (!has_path(d.drive)) d.drive = prop_str(bb, "Drive");
                    system = prop_bool(bb, "HintSystem");
                    g_object_unref(bb);
                }
            }
            if (GDBusProxy *drive = iface(d.drive, kDrive)) {
                d.removable = prop_bool(drive, "Removable") || prop_bool(drive, "MediaRemovable");
                d.canEject = prop_bool(drive, "Ejectable");
                d.canPowerOff = prop_bool(drive, "CanPowerOff");
                d.optical = prop_bool(drive, "Optical");
                std::string bus = prop_str(drive, "ConnectionBus");
                if (bus == "usb" || bus == "sdio" || bus == "ieee1394") d.removable = true;
                g_object_unref(drive);
            }
            if (d.key.empty()) d.key = d.devicePath;
            if (d.icon.empty())
                d.icon = d.optical ? "media-optical" : d.removable ? "drive-removable-media" : "drive-harddisk";
            // A padlock while locked; themes without an encrypted-drive icon have "changes-prevent".
            if (d.locked) d.icon = ". GThemedIcon drive-harddisk-encrypted changes-prevent-symbolic " + d.icon;
            if (label.empty()) {
                if (d.mountPath == "/") label = _("Root");
                else label = printf_str(_("%s Volume"), format_size(d.size).c_str());
            }
            d.label = label;
            bool boot = starts_with(d.mountPath, "/boot") || d.mountPath == "/efi";
            bool efi = d.mountPath.empty() && system && d.fsType == "vfat" && d.size < (1ull << 30);
            if (!boot && !efi) out.push_back(d);
        }
        g_object_unref(bi);
        if (fi) g_object_unref(fi);
        if (ei) g_object_unref(ei);
    }
    g_list_free_full(objects, g_object_unref);
    std::stable_sort(out.begin(), out.end(), [](const Device &a, const Device &b) {
        if ((a.mountPath == "/") != (b.mountPath == "/")) return a.mountPath == "/";
        if (a.removable != b.removable) return !a.removable;
        return a.devicePath < b.devicePath;
    });
}

// Phones, cameras and players, which have no block device, and audio CDs.
void DeviceManager::addVolumes(std::vector<Device> &out)
{
    if (!monitor_) return;
    GList *volumes = g_volume_monitor_get_volumes(monitor_);
    for (GList *l = volumes; l; l = l->next) {
        GVolume *v = G_VOLUME(l->data);
        GMount *m = g_volume_get_mount(v);
        GFile *root = m ? g_mount_get_root(m) : g_volume_get_activation_root(v);
        GFile *activation = g_volume_get_activation_root(v);
        if ((root && is_device_scheme(root)) || (activation && is_device_scheme(activation))) {
            Device d;
            d.key = volume_key(v);
            d.id = "volume:" + d.key;
            d.label = take(g_volume_get_name(v));
            GIcon *icon = g_volume_get_icon(v);
            d.icon = icon_string(icon, "multimedia-player");
            if (icon) g_object_unref(icon);
            d.devicePath = take(g_volume_get_identifier(v, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE));
            if (m) {
                d.uri = take(g_file_get_uri(root));
                if (g_file_is_native(root)) d.mountPath = take(g_file_get_path(root));
                d.canUnmount = g_mount_can_unmount(m);
            }
            d.removable = true;
            d.canEject = g_volume_can_eject(v);
            d.optical = (root && g_file_has_uri_scheme(root, "cdda")) || (activation && g_file_has_uri_scheme(activation, "cdda"));
            d.portable = !d.optical;
            if (d.portable && m) d.linkTarget = take(g_file_get_path(root));   // gvfs's FUSE folder for mtp://…
            out.push_back(d);
        }
        if (activation) g_object_unref(activation);
        if (root) g_object_unref(root);
        if (m) g_object_unref(m);
    }
    g_list_free_full(volumes, g_object_unref);
    // A device that is mounted without a volume (mounted by hand with gio).
    GList *mounts = g_volume_monitor_get_mounts(monitor_);
    for (GList *l = mounts; l; l = l->next) {
        GMount *m = G_MOUNT(l->data);
        GVolume *v = g_mount_get_volume(m);
        GFile *root = g_mount_get_root(m);
        if (!v && root && is_device_scheme(root) && !g_mount_is_shadowed(m)) {
            Device d;
            d.uri = take(g_file_get_uri(root));
            d.key = d.uri;
            d.id = "volume:" + d.key;
            d.label = take(g_mount_get_name(m));
            GIcon *icon = g_mount_get_icon(m);
            d.icon = icon_string(icon, "multimedia-player");
            if (icon) g_object_unref(icon);
            d.removable = true;
            d.canUnmount = g_mount_can_unmount(m);
            d.canEject = g_mount_can_eject(m);
            d.portable = !g_file_has_uri_scheme(root, "cdda");
            if (d.portable) d.linkTarget = take(g_file_get_path(root));
            if (std::none_of(out.begin(), out.end(), [&](const Device &o) { return o.uri == d.uri; })) out.push_back(d);
        }
        if (root) g_object_unref(root);
        if (v) g_object_unref(v);
    }
    g_list_free_full(mounts, g_object_unref);
}

// What the other two don't know: network and FUSE mounts, and every mount when UDisks2 is not there.
void DeviceManager::addMounts(std::vector<Device> &out, bool haveBlockDevices)
{
    GList *mounts = g_unix_mount_entries_get(nullptr);
    for (GList *l = mounts; l; l = l->next) {
        auto *m = static_cast<GUnixMountEntry *>(l->data);
        std::string path = g_unix_mount_entry_get_mount_path(m);
        const char *type = g_unix_mount_entry_get_fs_type(m);
        bool network = network_fs(type) && !g_unix_mount_entry_is_system_internal(m);
        bool local = !haveBlockDevices && (path == "/" || g_unix_mount_entry_guess_should_display(m));
        bool known = std::any_of(out.begin(), out.end(), [&](const Device &o) { return o.mountPath == path; });
        if ((network || local) && !known) {
            Device d;
            d.id = "mount:" + path;
            d.key = d.id;
            d.mountPath = path;
            d.uri = path_uri(path);
            d.devicePath = g_unix_mount_entry_get_device_path(m);
            d.fsType = type;
            d.network = network;
            d.label = path == "/" ? std::string(_("Root")) : take(g_unix_mount_entry_guess_name(m));
            d.icon = path == "/" ? "drive-harddisk" : network ? "folder-remote" : "drive-removable-media";
            d.canEject = !network && g_unix_mount_entry_guess_can_eject(m);
            d.canUnmount = path != "/";
            out.push_back(d);
        }
        g_unix_mount_entry_free(m);
    }
    g_list_free(mounts);
}

void DeviceManager::rebuild()
{
    std::vector<Device> out;
    bool udisks = udisksRunning();
    if (udisks) addBlockDevices(out);
    addVolumes(out);
    addMounts(out, udisks);
    assignAliases(out);
    devices_ = out;
    BLOG_DEBUG("devices", "%zu devices", devices_.size());
    auto copy = listeners_;
    for (auto &[id, l] : copy) l();
}

const Device *DeviceManager::find(const std::string &id) const
{
    for (auto &d : devices_)
        if (d.id == id) return &d;
    return nullptr;
}

const Device *DeviceManager::forUri(const std::string &uri) const
{
    const Device *best = nullptr;
    for (auto &d : devices_) {
        if (d.uri.empty() || !starts_with(uri, d.uri)) continue;
        // "file:///a/b" holds "file:///a/b/c", not "file:///a/bc".
        bool whole = uri.size() == d.uri.size() || d.uri.back() == '/' || uri[d.uri.size()] == '/';
        if (whole && (!best || d.uri.size() > best->uri.size())) best = &d;
    }
    return best;
}

const Device *DeviceManager::rootOf(const std::string &uri) const
{
    const Device *d = forUri(uri);
    if (!d) return nullptr;
    GFile *a = g_file_new_for_uri(uri.c_str()), *b = g_file_new_for_uri(d->uri.c_str());
    bool same = g_file_equal(a, b);
    g_object_unref(a);
    g_object_unref(b);
    return same ? d : nullptr;
}

void DeviceManager::call(const std::string &path, const char *interface, const char *method, GVariant *params, Done done)
{
    if (!mgr_ || !has_path(path)) {
        if (params) g_variant_unref(g_variant_ref_sink(params));
        if (done) done(false, _("The device is gone."));
        return;
    }
    GDBusConnection *bus = g_dbus_object_manager_client_get_connection(G_DBUS_OBJECT_MANAGER_CLIENT(mgr_));
    g_dbus_connection_call(bus, kBus, path.c_str(), interface, method, params ? params : no_options(), nullptr,
                           G_DBUS_CALL_FLAGS_NONE, G_MAXINT, nullptr, call_done, new CallData{std::move(done)});
}

namespace {
GVolume *find_volume(GVolumeMonitor *monitor, const std::string &key)
{
    GVolume *found = nullptr;
    GList *volumes = g_volume_monitor_get_volumes(monitor);
    for (GList *l = volumes; l; l = l->next)
        if (!found && volume_key(G_VOLUME(l->data)) == key) found = G_VOLUME(g_object_ref(l->data));
    g_list_free_full(volumes, g_object_unref);
    return found;
}

GMount *find_mount(GVolumeMonitor *monitor, const std::string &uri)
{
    GMount *found = nullptr;
    GList *mounts = g_volume_monitor_get_mounts(monitor);
    for (GList *l = mounts; l; l = l->next) {
        GFile *root = g_mount_get_root(G_MOUNT(l->data));
        if (!found && root && take(g_file_get_uri(root)) == uri) found = G_MOUNT(g_object_ref(l->data));
        if (root) g_object_unref(root);
    }
    g_list_free_full(mounts, g_object_unref);
    return found;
}

void finish(GError *err, bool ok, const std::string &result, DeviceManager::Done &done)
{
    if (ok) {
        if (done) done(true, result);
    } else {
        if (err) g_dbus_error_strip_remote_error(err);
        if (done) done(false, err ? err->message : "");
    }
    if (err) g_error_free(err);
}
} // namespace

void DeviceManager::mount(const std::string &id, GMountOperation *op, Done done)
{
    std::shared_ptr<GMountOperation> keep(op, [](GMountOperation *o) { if (o) g_object_unref(o); });
    const Device *d = find(id);
    if (!d) {
        if (done) done(false, _("The device is gone."));
        return;
    }
    if (!d->uri.empty()) {
        if (done) done(true, d->uri);
        return;
    }
    if (starts_with(id, "volume:")) {
        GVolume *v = monitor_ ? find_volume(monitor_, id.substr(7)) : nullptr;
        if (!v) {
            if (done) done(false, _("The device is gone."));
            return;
        }
        struct Data {
            DeviceManager *self;
            Done done;
        };
        g_volume_mount(v, G_MOUNT_MOUNT_NONE, op, nullptr, [](GObject *src, GAsyncResult *res, gpointer p) {
            std::unique_ptr<Data> data(static_cast<Data *>(p));
            GError *err = nullptr;
            bool ok = g_volume_mount_finish(G_VOLUME(src), res, &err);
            if (!ok && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED)) {
                g_clear_error(&err);
                ok = true;
            }
            std::string uri;
            if (ok) {
                GMount *m = g_volume_get_mount(G_VOLUME(src));
                GFile *root = m ? g_mount_get_root(m) : g_volume_get_activation_root(G_VOLUME(src));
                if (root) uri = take(g_file_get_uri(root));
                if (root) g_object_unref(root);
                if (m) g_object_unref(m);
            }
            data->self->scheduleRebuild();
            finish(err, ok, uri, data->done);
        }, new Data{this, std::move(done)});
        g_object_unref(v);
        return;
    }
    if (d->locked) {
        if (done) done(false, _("This device cannot be mounted."));   // the caller asks for the passphrase and calls unlock()
        return;
    }
    GDBusProxy *fs = starts_with(id, "mount:") ? nullptr : iface(id, kFs);
    if (!fs) {
        if (done) done(false, _("This device cannot be mounted."));
        return;
    }
    g_object_unref(fs);
    call(id, kFs, "Mount", nullptr, [done](bool ok, const std::string &r) {
        if (done) done(ok, ok ? path_uri(r) : r);
    });
}

void DeviceManager::unlock(const std::string &id, const std::string &passphrase, Done done)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    call(id, kEncrypted, "Unlock", g_variant_new("(sa{sv})", passphrase.c_str(), &b), [this, done](bool ok, const std::string &r) {
        if (!ok) {
            if (done) done(false, r);
            return;
        }
        scheduleRebuild();
        // r is the unlocked block device; its file system gets mounted like any other.
        call(r, kFs, "Mount", nullptr, [done](bool ok2, const std::string &r2) {
            if (done) done(ok2, ok2 ? path_uri(r2) : r2);
        });
    });
}

void DeviceManager::unmount(const std::string &id, Done done)
{
    const Device *d = find(id);
    if (!d) {
        if (done) done(false, _("The device is gone."));
        return;
    }
    if (starts_with(id, "volume:") || starts_with(id, "mount:")) {
        GMount *m = nullptr;
        if (starts_with(id, "volume:")) {
            m = monitor_ && !d->uri.empty() ? find_mount(monitor_, d->uri) : nullptr;
        } else {
            GFile *f = g_file_new_for_path(d->mountPath.c_str());
            m = g_file_find_enclosing_mount(f, nullptr, nullptr);
            g_object_unref(f);
        }
        if (!m) {
            if (done) done(d->uri.empty(), d->uri.empty() ? std::string() : std::string(_("This device cannot be unmounted.")));
            return;
        }
        struct Data {
            DeviceManager *self;
            Done done;
        };
        g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, nullptr, nullptr, [](GObject *src, GAsyncResult *res, gpointer p) {
            std::unique_ptr<Data> data(static_cast<Data *>(p));
            GError *err = nullptr;
            bool ok = g_mount_unmount_with_operation_finish(G_MOUNT(src), res, &err);
            data->self->scheduleRebuild();
            finish(err, ok, {}, data->done);
        }, new Data{this, std::move(done)});
        g_object_unref(m);
        return;
    }
    std::string backing = d->cryptoBacking;
    auto lock = [this, backing, done](bool ok, const std::string &r) {
        // Lock an encrypted volume again, as Dolphin does; the passphrase is asked for at the next mount.
        if (ok && has_path(backing)) call(backing, kEncrypted, "Lock", nullptr, done);
        else if (done) done(ok, r);
    };
    if (d->mountPath.empty()) lock(true, {});
    else call(id, kFs, "Unmount", nullptr, lock);
}

void DeviceManager::unmountAll(std::vector<std::string> ids, Done done)
{
    if (ids.empty()) {
        if (done) done(true, {});
        return;
    }
    std::string id = ids.back();
    ids.pop_back();
    unmount(id, [this, ids, done](bool ok, const std::string &r) {
        if (ok) unmountAll(ids, done);
        else if (done) done(false, r);
    });
}

void DeviceManager::eject(const std::string &id, Done done)
{
    const Device *d = find(id);
    if (!d) {
        if (done) done(false, _("The device is gone."));
        return;
    }
    if (starts_with(id, "volume:")) {
        GVolume *v = monitor_ ? find_volume(monitor_, id.substr(7)) : nullptr;
        if (!v || !g_volume_can_eject(v)) {
            if (v) g_object_unref(v);
            unmount(id, std::move(done));
            return;
        }
        struct Data {
            DeviceManager *self;
            Done done;
        };
        g_volume_eject_with_operation(v, G_MOUNT_UNMOUNT_NONE, nullptr, nullptr, [](GObject *src, GAsyncResult *res, gpointer p) {
            std::unique_ptr<Data> data(static_cast<Data *>(p));
            GError *err = nullptr;
            bool ok = g_volume_eject_with_operation_finish(G_VOLUME(src), res, &err);
            data->self->scheduleRebuild();
            finish(err, ok, {}, data->done);
        }, new Data{this, std::move(done)});
        g_object_unref(v);
        return;
    }
    if (starts_with(id, "mount:")) {
        unmount(id, std::move(done));
        return;
    }
    std::string drivePath = d->drive;
    bool canEject = d->canEject, canPowerOff = d->canPowerOff;
    // A drive only powers off when none of its volumes is mounted.
    std::vector<std::string> ids;
    for (auto &o : devices_)
        if (o.id != id && has_path(drivePath) && o.drive == drivePath && (!o.mountPath.empty() || has_path(o.cryptoBacking)))
            ids.push_back(o.id);
    ids.push_back(id);
    std::reverse(ids.begin(), ids.end());   // unmountAll starts at the end: this device last
    unmountAll(ids, [this, drivePath, canEject, canPowerOff, done](bool ok, const std::string &err) {
        GDBusProxy *drive = ok ? iface(drivePath, kDrive) : nullptr;
        if (drive) g_object_unref(drive);
        if (!drive || (!canEject && !canPowerOff)) {
            if (done) done(ok, err);
            return;
        }
        call(drivePath, kDrive, canEject ? "Eject" : "PowerOff", nullptr,
             [this, drivePath, canEject, canPowerOff, done](bool ok2, const std::string &e2) {
            // USB sticks have no media to eject, but can be powered off; after an eject, power off too.
            if (canEject && canPowerOff) call(drivePath, kDrive, "PowerOff", nullptr, [done, ok2, e2](bool ok3, const std::string &e3) {
                if (done) done(ok2 || ok3, ok2 ? std::string() : e3);
            });
            else if (done) done(ok2, e2);
        });
    });
}

int DeviceManager::addListener(std::function<void()> l)
{
    static int next = 1;
    listeners_.emplace_back(next, std::move(l));
    return next++;
}

void DeviceManager::removeListener(int id)
{
    for (auto it = listeners_.begin(); it != listeners_.end(); ++it)
        if (it->first == id) {
            listeners_.erase(it);
            return;
        }
}

} // namespace beluga
