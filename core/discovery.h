/*
 * discovery.h
 *
 * Finding tuners: HDHomeRun devices (broadcast discovery, the
 * hdhomerun_config fallback, single addresses, the remembered addresses)
 * and, on Linux, USB tuners on the cxd28xx driver, as the TUI finds them.
 * Part of hdhr_core, the code shared by the HDHomeRun Qt tools.
 *
 * Everything here blocks on the network, so call it from a background
 * thread (none of it touches the UI).
 *
 * HDHomeRun QUI - Copyright (C) 2025 - Mark J. Colombo
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef DISCOVERY_H
#define DISCOVERY_H

#include "hdhr_common.h"
#include <QList>
#include <QString>
#include <QStringList>

struct FoundDevice {
    QString ip;
    QString device_id;
    int tuner_count = 0;          // 0 = a remembered address that didn't answer
    bool remembered = false;
    bool discovered = false;      // found by broadcast discovery
    // USB tuner when >= 0: its /dev/dvb adapter number. device_id is then
    // its name ("GTMedia-0" on the cxd28xx driver, e.g. the HDTV Mate;
    // "DVB-1" on a standard DVB driver), usb_kind its tuner_kind (tuner.h).
    int usb_adapter = -1;
    int usb_kind = 0;
    QString usb_title;            // e.g. "Tuner GTMedia-0 (/dev/dvb/adapter0, Sony CXD2878...)"
};

// USB tuners -- on the cxd28xx driver (/dev/dvb + /dev/alpraw), or ATSC 1.0
// tuners on standard DVB drivers -- via the TUI's tuner layer. Always empty
// on systems other than Linux.
QList<FoundDevice> discover_usb_tuners();

// Asks the device at ip for its ID and real tuner count. false if unreachable.
bool detect_device(const QString &ip, QString *device_id_out, int *tuner_count_out);

// USB tuners first (as the TUI lists them), then broadcast discovery, the
// hdhomerun_config fallback, and the remembered addresses (marked, or asked
// directly; tuner_count 0 if silent).
QList<FoundDevice> discover_all_devices(const QStringList &remembered_ips);

// hdhomerun_config, for the discovery fallback: on PATH, or (Windows) where
// SiliconDust's installer puts it. Empty if it isn't installed.
QString find_hdhomerun_config();

// Addresses added by hand ("Enter IP"), kept between runs. Stored in the
// HDHomeRunQUI settings, so every tool built on hdhr_core shares one list.
QStringList load_remembered_ips();
void save_remembered_ips(const QStringList &ips);

#endif // DISCOVERY_H
