// SPDX-License-Identifier: GPL-2.0-or-later
// Beluga: the Devices section of the Places panel (what KDE's Solid did).
//  - drives and partitions, also encrypted ones, from UDisks2 over D-Bus;
//  - phones, cameras and players (MTP, PTP, iOS) and audio CDs from GIO's volume monitor (gvfs);
//  - network and FUSE mounts from the mount table.
#pragma once

#include <gio/gio.h>

#include <functional>
#include <set>
#include <map>
#include <string>
#include <vector>

namespace beluga {

struct Device {
    std::string id;             // UDisks2 block object path, "volume:<key>" or "mount:<path>"
    std::string key;            // stays the same between sessions (file system UUID, …): for hiding a device
    std::string label;
    std::string icon;
    std::string devicePath;
    std::string mountPath;      // local folder; "" when not mounted or not a local folder
    std::string uri;            // the folder to open; "" when not mounted
    std::string fsType;
    guint64 size = 0;
    bool removable = false;
    bool canEject = false;
    bool canPowerOff = false;
    bool optical = false;
    bool locked = false;        // encrypted and not unlocked: mounting needs the passphrase
    bool canUnmount = true;
    bool network = false;       // a network or FUSE mount
    bool portable = false;      // a phone, camera or player (MTP, PTP, iOS)
    std::string alias;          // portable: its name in the stable device folder ("Pixel_7")
    std::string aliasPath;      // portable and mounted: <stable device folder>/<alias>, a link to linkTarget
    std::string linkTarget;     // portable and mounted: the folder gvfs gives it (its name changes between mounts)
    std::string drive;          // drive object path
    std::string cryptoBacking;  // the encrypted block device under an unlocked volume
};

class DeviceManager {
public:
    static DeviceManager &instance();
    void init();
    const std::vector<Device> &devices() const { return devices_; }
    bool ready() const { return ready_; }   // the first list is complete (UDisks2 answered, or isn't there)
    const Device *find(const std::string &id) const;
    // The mounted device that holds this location (the longest match), or nullptr.
    const Device *forUri(const std::string &uri) const;
    // The device whose top folder this location is, or nullptr.
    const Device *rootOf(const std::string &uri) const;

    // ok + the URI of the mounted folder, or !ok + error message. Called on the main thread.
    using Done = std::function<void(bool ok, const std::string &result)>;
    // op answers questions of phones and cameras; it may be nullptr. It is unreferenced when done.
    void mount(const std::string &id, GMountOperation *op, Done done);
    void unlock(const std::string &id, const std::string &passphrase, Done done);   // unlocks, then mounts
    void unmount(const std::string &id, Done done);
    void eject(const std::string &id, Done done);   // unmounts the whole drive, then ejects or powers off

    int addListener(std::function<void()> l);
    void removeListener(int id);

    // For tests: another volume monitor than GIO's own. Call before init().
    void setVolumeMonitor(GVolumeMonitor *monitor);

private:
    DeviceManager() = default;
    void rebuild();
    void scheduleRebuild();
    void addBlockDevices(std::vector<Device> &out);
    void addVolumes(std::vector<Device> &out);
    void addMounts(std::vector<Device> &out, bool haveBlockDevices);
    void assignAliases(std::vector<Device> &out);
    bool udisksRunning() const;
    void call(const std::string &path, const char *iface, const char *method, GVariant *params, Done done);
    void unmountAll(std::vector<std::string> ids, Done done);
    GDBusProxy *iface(const std::string &objectPath, const char *iface) const;
    static void managerReady(GObject *, GAsyncResult *res, gpointer self);
    GDBusObjectManager *mgr_ = nullptr;
    GVolumeMonitor *monitor_ = nullptr;
    GObject *mounts_ = nullptr;        // GUnixMountMonitor
    std::vector<Device> devices_;
    std::vector<std::pair<int, std::function<void()>>> listeners_;
    guint rebuildSource_ = 0;
    std::map<std::string, std::string> sessionNames_;   // device id -> alias, while it is plugged in
    std::set<std::string> ownLinks_;                    // the links this Beluga made
    bool initialised_ = false;
    bool ready_ = false;
};

// MTP, PTP, iOS and audio CD locations: devices, not network addresses.
bool is_device_scheme(GFile *f);

// Phones and cameras get a folder whose path stays the same: gvfs names their mount after what the device reports
// (mtp:host=<serial>, or its USB address), which differs between devices of a kind, and for some phones between
// two connections. <stable device folder>/<Name> is a link to wherever gvfs mounted it this time; the name is kept
// per device in ~/.config/beluga/devices.conf. Beluga shows that path and understands it when it is typed.
std::string device_alias_dir();                              // $XDG_RUNTIME_DIR/beluga
std::string device_alias_name(const std::string &label);     // "Pixel 7" -> "Pixel_7"
std::string device_alias_path(GFile *f);                     // the stable path of a file on such a device, or ""
std::string device_alias_target(const std::string &path);    // the URI behind a stable path, or "". Any thread.

} // namespace beluga
