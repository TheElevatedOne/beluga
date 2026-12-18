// SPDX-License-Identifier: GPL-2.0-or-later
// Beluga: the Devices section of the Places panel (what KDE's Solid did).
//  - drives and partitions, also encrypted ones, from UDisks2 over D-Bus;
//  - phones, cameras and players (MTP, PTP, iOS) and audio CDs from GIO's volume monitor (gvfs);
//  - network and FUSE mounts from the mount table.
#pragma once

#include <gio/gio.h>

#include <functional>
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
    std::string drive;          // drive object path
    std::string cryptoBacking;  // the encrypted block device under an unlocked volume
};

class DeviceManager {
public:
    static DeviceManager &instance();
    void init();
    const std::vector<Device> &devices() const { return devices_; }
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
    bool initialised_ = false;
};

// MTP, PTP, iOS and audio CD locations: devices, not network addresses.
bool is_device_scheme(GFile *f);

} // namespace beluga
