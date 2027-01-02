// SPDX-License-Identifier: GPL-2.0-or-later
// Beluga: the Places panel: places, remote locations, recent files, saved
// searches and devices (mount, unmount, safely remove).
#pragma once

#include "util.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <map>
#include <string>

namespace beluga {

class PlacesPanel {
public:
    PlacesPanel();
    ~PlacesPanel();
    GtkWidget *widget() const { return root_; }
    void setCurrentUri(const std::string &uri);
    void focus();
    // Self-test: opens the context menu of a place and runs one of its actions while the menu is up.
    void runMenuAction(int placeIndex, const std::string &action);
    // Self-test: the devices shown, and an action on one of them ("open" clicks it; else a context menu action).
    std::vector<std::string> deviceLabels() const;
    bool runDeviceAction(const std::string &label, const std::string &action);

    std::function<void(const std::string &uri)> onNavigate;
    std::function<void(const std::string &uri)> onOpenInNewTab;
    std::function<void(const std::string &uri)> onOpenInNewWindow;
    std::function<void(const std::string &uri)> onOpenInSplitView;
    std::function<void(GFile *dest, GdkFileList *files, GdkModifierType mods, GtkWidget *w, double x, double y)> onDrop;
    std::function<void(const std::string &uri)> onProperties;
    std::function<void(const std::string &message)> onError;

    void spaceChanged(const std::string &mountPath);   // the free space of a device is known: show it

private:
    void rebuild();
    void mountDevice(const std::string &id, bool open, bool newTab);
    void activateRow(GtkListBoxRow *row, bool newTab);
    void showMenu(GtkListBoxRow *row, double x, double y);
    void runRowAction(const std::string &action);
    GtkWidget *root_;
    GtkWidget *list_;
    std::string current_;
    int placesListener_ = 0;
    int devicesListener_ = 0;
    int settingsListener_ = 0;
    int trashListener_ = 0;
    std::map<std::string, GtkWidget *> spaceBars_;   // mount folder -> its usage bar (owned by the row)
    std::string menuKey_;   // row the context menu belongs to
    bool rebuilding_ = false;
    // Expires with the panel: device callbacks can arrive after the window closed.
    std::shared_ptr<void> life_ = std::make_shared<char>(0);
};

} // namespace beluga
