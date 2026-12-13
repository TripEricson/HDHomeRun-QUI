/*
 * discovery.cpp
 *
 * Finding HDHomeRun devices.
 * Part of hdhr_core, the code shared by the HDHomeRun Qt tools.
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

#include "discovery.h"
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <cstdio>

extern "C" {
#include "tuner.h"
}

QList<FoundDevice> discover_usb_tuners()
{
    QList<FoundDevice> found;
    struct tuner_info list[16];
    int n = tuner_discover_local(list, 16);
    for (int i = 0; i < n; i++) {
        if (list[i].kind != TUNER_KIND_CXD28XX && list[i].kind != TUNER_KIND_DVB) continue;
        FoundDevice d;
        d.device_id = QString::fromUtf8(list[i].name);
        d.tuner_count = 1;
        d.discovered = true;
        d.usb_adapter = list[i].tuner_index;
        d.usb_kind = list[i].kind;
        d.usb_title = QString::fromUtf8(list[i].title);
        found.append(d);
    }
    return found;
}

QList<FoundDevice> discover_all_devices(const QStringList &remembered_ips)
{
    QList<FoundDevice> found;
    QList<FoundDevice> usb = discover_usb_tuners();

    struct hdhomerun_discover_t *ds = hdhomerun_discover_create(NULL);
    if (ds) {
        uint32_t device_types[1] = { HDHOMERUN_DEVICE_TYPE_TUNER };
        // IPv4 broadcast discovery (as in the TUI)
        if (hdhomerun_discover2_find_devices_broadcast(ds, HDHOMERUN_DISCOVER_FLAGS_IPV4_GENERAL, device_types, 1) > 0) {
            for (struct hdhomerun_discover2_device_t *device = hdhomerun_discover2_iter_device_first(ds);
                 device; device = hdhomerun_discover2_iter_device_next(device)) {
                FoundDevice d;
                d.device_id = QString::number(hdhomerun_discover2_device_get_device_id(device), 16).toUpper();
                d.tuner_count = hdhomerun_discover2_device_get_tuner_count(device);

                struct hdhomerun_discover2_device_if_t *device_if = hdhomerun_discover2_iter_device_if_first(device);
                char ip_str[64] = {0};
                if (device_if) {
                    struct sockaddr_storage ip_address;
                    hdhomerun_discover2_device_if_get_ip_addr(device_if, &ip_address);
                    hdhomerun_sock_sockaddr_to_ip_str(ip_str, (struct sockaddr *)&ip_address, true);
                }
                d.ip = QString::fromUtf8(ip_str);
                d.discovered = true;
                if (d.tuner_count > 0) found.append(d);
            }
        }
        hdhomerun_discover_destroy(ds);
    }

    // Fallback kept just in case, but discovery above should suffice.
    // Only if hdhomerun_config is installed (on Windows it usually isn't on PATH).
    QString hdhr_config = found.isEmpty() ? find_hdhomerun_config() : QString();
    if (found.isEmpty() && hdhr_config.isEmpty()) {
        qDebug() << "Library scan found nothing, and hdhomerun_config isn't installed for the fallback.";
    }
    if (found.isEmpty() && !hdhr_config.isEmpty()) {
        qDebug() << "Library scan failed/empty. Trying" << hdhr_config << "discover...";
        QProcess discoverProc;
        discoverProc.start(hdhr_config, QStringList() << "discover");
        discoverProc.waitForFinished(5000);   // off the GUI thread, so it can take its time

        QString output = discoverProc.readAllStandardOutput();
        for (const QString &line : output.split('\n')) {
            if (!line.startsWith("hdhomerun device", Qt::CaseInsensitive)) continue;
            QStringList parts = line.split(' ', Qt::SkipEmptyParts);
            if (parts.size() < 6) continue;
            QString ip_addr = parts[5].trimmed();

            // Ask the device for its real tuner count
            FoundDevice d;
            d.ip = ip_addr;
            d.discovered = true;
            if (detect_device(ip_addr, &d.device_id, &d.tuner_count)) {
                found.append(d);
            } else {
                qDebug() << "hdhomerun_config listed" << ip_addr << "but it didn't answer.";
            }
        }
    }

    // Remembered addresses (from Enter IP). Ones discovery already found are
    // just marked; the rest are asked directly; no answer -> tuner_count 0.
    for (const QString &ip : remembered_ips) {
        bool already = false;
        for (FoundDevice &f : found) {
            if (f.ip == ip) { f.remembered = true; already = true; break; }
        }
        if (already) continue;

        FoundDevice d;
        d.ip = ip;
        d.remembered = true;
        if (detect_device(ip, &d.device_id, &d.tuner_count)) {
            // Same device, found by discovery under another address?
            for (FoundDevice &f : found) {
                if (f.device_id == d.device_id) { f.remembered = true; already = true; break; }
            }
            if (already) continue;
        } else {
            d.tuner_count = 0;
        }
        found.append(d);
    }
    return usb + found;
}

// Asks the device itself for its ID and tuner count, instead of guessing from
// the device ID. First a targeted discovery (UDP to that one address, which
// reports the tuner count); if that gets no answer -- some routed networks drop
// it -- falls back to the TCP control connection and probes /tunerN/status.
bool detect_device(const QString &ip, QString *device_id_out, int *tuner_count_out)
{
    *device_id_out = QString();
    *tuner_count_out = 0;

    struct sockaddr_storage addr;
    if (hdhomerun_sock_ip_str_to_sockaddr(ip.toUtf8().constData(), &addr)) {
        struct hdhomerun_discover_t *ds = hdhomerun_discover_create(NULL);
        if (ds) {
            uint32_t types[1] = { HDHOMERUN_DEVICE_TYPE_TUNER };
            if (hdhomerun_discover2_find_devices_targeted(ds, (const struct sockaddr *)&addr, types, 1) > 0) {
                struct hdhomerun_discover2_device_t *d = hdhomerun_discover2_iter_device_first(ds);
                if (d) {
                    *device_id_out = QString::number(hdhomerun_discover2_device_get_device_id(d), 16).toUpper();
                    *tuner_count_out = hdhomerun_discover2_device_get_tuner_count(d);
                }
            }
            hdhomerun_discover_destroy(ds);
        }
        if (!device_id_out->isEmpty() && *tuner_count_out > 0) return true;
    }

    // Fallback: control connection
    struct hdhomerun_device_t *dev = hdhomerun_device_create_from_str(ip.toUtf8().constData(), NULL);
    if (!dev) return false;

    uint32_t id = hdhomerun_device_get_device_id(dev);
    if (id == 0) {                      // nothing answered at that address
        hdhomerun_device_destroy(dev);
        return false;
    }
    *device_id_out = QString::number(id, 16).toUpper();

    int count = 0;
    for (int t = 0; t < 16; t++) {
        char path[32];
        char *val = NULL;
        snprintf(path, sizeof(path), "/tuner%d/status", t);
        if (hdhomerun_device_get_var(dev, path, &val, NULL) <= 0) break;   // no such tuner
        count++;
    }
    hdhomerun_device_destroy(dev);

    *tuner_count_out = count;
    return count > 0;
}

QString find_hdhomerun_config()
{
    QString found = QStandardPaths::findExecutable("hdhomerun_config");
#ifdef Q_OS_WIN
    if (found.isEmpty()) {
        for (const char *env : { "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432" }) {
            QString c = qEnvironmentVariable(env) + "/Silicondust/HDHomeRun/hdhomerun_config.exe";
            if (!qEnvironmentVariable(env).isEmpty() && QFileInfo(c).isExecutable()) return QDir::cleanPath(c);
        }
    }
#endif
    return found;
}

QStringList load_remembered_ips()
{
    QSettings settings("HDHomeRunQUI", "Config");
    return settings.value("RememberedIPs").toStringList();
}

void save_remembered_ips(const QStringList &ips)
{
    QSettings settings("HDHomeRunQUI", "Config");
    settings.setValue("RememberedIPs", ips);
}
