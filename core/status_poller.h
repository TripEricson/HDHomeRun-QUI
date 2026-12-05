/*
 * status_poller.h
 *
 * Tuner status, read on a background thread so a slow or unreachable
 * device never freezes the window.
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

#ifndef STATUS_POLLER_H
#define STATUS_POLLER_H

#include "hdhr_common.h"
#include <QObject>
#include <QMetaType>
#include <cstring>

// --- One poll's worth of tuner data, copied out of libhdhomerun's buffers ---
struct TunerSnapshot {
    int generation = 0;          // matches the owner's device generation when current
    bool ok = false;             // tuner status read succeeded
    struct hdhomerun_tuner_status_t status;
    QString raw_status;
    QString plpinfo;             // ATSC 3.0 only
    QString streaminfo;          // when locked
    QString debug;
    QString target;
    QString l1detail;            // ATSC 3.0 on models that report dBm
    qint64 timestamp_ms = 0;
    TunerSnapshot() { memset(&status, 0, sizeof(status)); }
};
Q_DECLARE_METATYPE(TunerSnapshot)

// --- Status poller: runs in its own thread with its own device handle. Move
// it to a QThread, then call set_device / poll through queued invocations. ---
class StatusPoller : public QObject {
    Q_OBJECT
public:
    explicit StatusPoller(QObject *parent = nullptr) : QObject(parent) {}
    ~StatusPoller();

public slots:
    void set_device(QString dev_str, int tuner, int generation);
    void poll();

signals:
    void snapshot_ready(TunerSnapshot snap);

private:
    struct hdhomerun_device_t *device = nullptr;
    int tuner_index = 0;
    int current_generation = 0;
};

#endif // STATUS_POLLER_H
