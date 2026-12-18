// SPDX-License-Identifier: GPL-2.0-or-later
// Beluga: --selftest, the Devices part. A private D-Bus daemon with a stand-in for UDisks2 and a
// stand-in volume monitor (a phone), so the test sees the same devices on every machine and never
// touches the real ones.
#pragma once

#include <functional>
#include <string>

namespace beluga {

class MainWindow;

namespace selftest {

using Check = std::function<void(bool ok, const std::string &what)>;

// Before the first window: starts the private bus and puts the stand-ins in place. root is the test's folder.
bool devices_start(const std::string &root);
void devices_tests(MainWindow *w, const Check &check, const std::function<void(int)> &wait_ms,
                   const std::function<void(const std::string &)> &shot);
void devices_stop();

} // namespace selftest
} // namespace beluga
