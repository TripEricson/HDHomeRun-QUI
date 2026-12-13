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
#include <functional>

struct tuner;   // a USB tuner, from the TUI's tuner layer (tuner.h)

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
// it to a QThread, then call set_device / poll through queued invocations.
//
// For a USB tuner (cxd28xx), the poller's thread also owns the tuner itself:
// that tuner's "auto" tuning (trying 8VSB, then ATSC 3.0) moves along as its
// status is read, so tuning and status have to share one handle. Other
// threads reach it through with_usb_tuner(). Its readings are turned into
// the HDHomeRun's text formats, so the window shows both kinds alike. ---
class StatusPoller : public QObject {
    Q_OBJECT
public:
    explicit StatusPoller(QObject *parent = nullptr) : QObject(parent) {}
    ~StatusPoller();

    // Runs fn on the poller's thread with the open USB tuner, and waits for
    // it. false (fn not run) if no USB tuner is open. Call it from another
    // thread (or the poller's own); fn must not wait on the caller's thread.
    bool with_usb_tuner(const std::function<void(struct tuner *)> &fn);
    // A reading from the USB tuner right now (as poll() would make), for
    // loops like seek that can't wait for the next poll. false if none.
    bool usb_status_now(TunerSnapshot *snap);

public slots:
    void set_device(QString dev_str, int tuner, int generation);   // HDHomeRun (empty: none)
    void set_usb_device(int adapter, int kind, int generation);    // USB tuner /dev/dvb/adapterN (kind: tuner_kind)
    void poll();

signals:
    void snapshot_ready(TunerSnapshot snap);
    void usb_device_opened(bool ok, bool read_only);   // after set_usb_device

private:
    void close_all();
    void poll_usb(TunerSnapshot &snap);

    struct hdhomerun_device_t *device = nullptr;
    struct tuner *usb = nullptr;
    int tuner_index = 0;
    int current_generation = 0;
};

#endif // STATUS_POLLER_H
