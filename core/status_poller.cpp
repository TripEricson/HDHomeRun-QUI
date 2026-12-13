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
#include <QThread>

extern "C" {
#include "tuner.h"
}

StatusPoller::~StatusPoller() {
    close_all();
}

void StatusPoller::close_all() {
    if (device) { hdhomerun_device_destroy(device); device = nullptr; }
    if (usb) { tuner_close(usb); usb = nullptr; }
}

bool StatusPoller::with_usb_tuner(const std::function<void(struct tuner *)> &fn) {
    bool ran = false;
    auto job = [this, &fn, &ran]() {
        if (!usb) return;
        fn(usb);
        ran = true;
    };
    if (QThread::currentThread() == thread()) job();
    else QMetaObject::invokeMethod(this, job, Qt::BlockingQueuedConnection);
    return ran;
}

bool StatusPoller::usb_status_now(TunerSnapshot *snap) {
    bool ok = false;
    with_usb_tuner([this, snap, &ok](struct tuner *) {
        *snap = TunerSnapshot();
        snap->generation = current_generation;
        snap->timestamp_ms = QDateTime::currentMSecsSinceEpoch();
        poll_usb(*snap);
        ok = snap->ok;
    });
    return ok;
}

void StatusPoller::set_usb_device(int adapter, int kind, int generation) {
    close_all();
    current_generation = generation;
    tuner_index = adapter;
    struct tuner_info info;
    memset(&info, 0, sizeof(info));
    info.kind = (enum tuner_kind)kind;
    info.tuner_index = adapter;
    snprintf(info.addr, sizeof(info.addr), "/dev/dvb/adapter%d", adapter);
    snprintf(info.name, sizeof(info.name), kind == TUNER_KIND_DVB ? "DVB-%d" : "GTMedia-%d", adapter);
    usb = tuner_open(&info);
    // Opened read-only if another program is already tuning it
    bool read_only = false;
    const char *version = NULL;
    if (usb && tuner_get_version(usb, &version) > 0 && version) read_only = strstr(version, "read-only") != NULL;
    emit usb_device_opened(usb != nullptr, read_only);
}

void StatusPoller::set_device(QString dev_str, int tuner, int generation) {
    close_all();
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

    if (usb) { poll_usb(snap); emit snapshot_ready(snap); return; }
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

// A USB tuner's reading, in the HDHomeRun's text formats: the status line
// ("ch=... lock=... ss=NN(-xx dBm) snq=NN(yy dB) seq=NN"), plpinfo as the
// tuner layer already builds it, and the bitrate as a "flt: bps=" debug line.
// No program list, stream info or target: this tuner doesn't report them.
void StatusPoller::poll_usb(TunerSnapshot &snap) {
    struct tuner_status st;
    if (tuner_get_status(usb, &st) <= 0) return;
    snap.ok = true;

    snprintf(snap.status.channel, sizeof(snap.status.channel), "%.*s", (int)sizeof(snap.status.channel) - 1, st.channel);
    snprintf(snap.status.lock_str, sizeof(snap.status.lock_str), "%.*s", (int)sizeof(snap.status.lock_str) - 1, st.lock_str);
    bool locked = strcmp(st.lock_str, "none") != 0;
    bool atsc3 = strcmp(st.lock_str, "atsc3") == 0;
    snap.status.signal_present = st.signal_strength > 0;
    snap.status.lock_supported = locked;
    snap.status.signal_strength = st.signal_strength;
    snap.status.signal_to_noise_quality = st.signal_to_noise_quality;
    snap.status.symbol_error_quality = st.symbol_error_quality;
    if (st.bps != TUNER_NO_VALUE) snap.status.raw_bits_per_second = (uint32_t)st.bps;

    // dBm / dB in brackets as the HDHomeRun "tech" models show them. Only
    // with a dBm value: the window takes "ss=...(" as the sign of one.
    bool dbm = st.strength_dbm != TUNER_NO_VALUE;
    QString raw = QString("ch=%1 lock=%2 ss=%3").arg(st.channel).arg(st.lock_str).arg(st.signal_strength);
    if (dbm) raw += QString("(%1 dBm)").arg(st.strength_dbm);
    raw += QString(" snq=%1").arg(st.signal_to_noise_quality);
    if (dbm && st.snr_db != TUNER_NO_VALUE) raw += QString("(%1 dB)").arg(st.snr_db);
    raw += QString(" seq=%1").arg(st.symbol_error_quality);
    if (st.bps != TUNER_NO_VALUE) raw += QString(" bps=%1").arg(st.bps);
    snap.raw_status = raw;

    if (st.bps != TUNER_NO_VALUE) snap.debug = QString("flt: bps=%1\n").arg(st.bps);

    const char *text = NULL;
    if (atsc3 && tuner_get_plpinfo(usb, &text) > 0 && text) snap.plpinfo = QString::fromUtf8(text);
    text = NULL;
    if (locked && tuner_get_streaminfo(usb, &text) > 0 && text) snap.streaminfo = QString::fromUtf8(text);
    text = NULL;
    if (locked && atsc3 && tuner_get_l1_string(usb, &text) > 0 && text) snap.l1detail = QString::fromUtf8(text);
}
