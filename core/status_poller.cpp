/*
 * status_poller.cpp
 *
 * Tuner status, read on a background thread with its own device handle.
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

#include "status_poller.h"
#include <QDateTime>

StatusPoller::~StatusPoller() {
    if (device) hdhomerun_device_destroy(device);
}

void StatusPoller::set_device(QString dev_str, int tuner, int generation) {
    if (device) { hdhomerun_device_destroy(device); device = nullptr; }
    current_generation = generation;
    tuner_index = tuner;
    if (dev_str.isEmpty()) return;
    device = hdhomerun_device_create_from_str(dev_str.toUtf8().constData(), NULL);
    if (device) hdhomerun_device_set_tuner(device, tuner);
}

void StatusPoller::poll() {
    TunerSnapshot snap;
    snap.generation = current_generation;
    snap.timestamp_ms = QDateTime::currentMSecsSinceEpoch();

    if (!device) { emit snapshot_ready(snap); return; }

    // Every char* from libhdhomerun is copied into a QString immediately,
    // because the next call on this handle overwrites the buffer.
    char *s = NULL;
    if (hdhomerun_device_get_tuner_status(device, &s, &snap.status) <= 0) {
        emit snapshot_ready(snap);
        return;
    }
    snap.ok = true;
    snap.raw_status = QString::fromUtf8(s);
    bool tech = status_has_dbm(s);

    bool locked = strcmp(snap.status.lock_str, "none") != 0;
    bool atsc3 = strstr(snap.status.lock_str, "atsc3") != NULL ||
                 strncmp(snap.status.channel, "atsc3:", 6) == 0;

    if (atsc3) {
        s = NULL;
        if (hdhomerun_device_get_tuner_plpinfo(device, &s) > 0 && s) snap.plpinfo = QString::fromUtf8(s);
    }
    if (locked) {
        s = NULL;
        if (hdhomerun_device_get_tuner_streaminfo(device, &s) > 0 && s) snap.streaminfo = QString::fromUtf8(s);
    }

    QByteArray debug_path = QString("/tuner%1/debug").arg(tuner_index).toLatin1();
    s = NULL;
    if (hdhomerun_device_get_var(device, debug_path.constData(), &s, NULL) > 0 && s) snap.debug = QString::fromUtf8(s);

    s = NULL;
    if (hdhomerun_device_get_tuner_target(device, &s) > 0 && s) snap.target = QString::fromUtf8(s);

    if (locked && atsc3 && tech) {
        QByteArray l1_path = QString("/tuner%1/l1detail").arg(tuner_index).toLatin1();
        s = NULL;
        if (hdhomerun_device_get_var(device, l1_path.constData(), &s, NULL) > 0 && s) snap.l1detail = QString::fromUtf8(s);
    }

    emit snapshot_ready(snap);
}
