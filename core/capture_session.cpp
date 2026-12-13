/*
 * capture_session.cpp
 *
 * One capture on one tuner: ATSC 1.0 transport streams and ATSC 3.0
 * DBG/PCAP captures, with restarts on errors.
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

#include "capture_session.h"
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <cerrno>
#include <cstring>

// l1_detail_parser.* and l1_details.* are the shared TUI/RENDER files, used
// unchanged. tuner.h / tuner_qui.c supply the tuner calls l1_details.c needs.
// tuner.h / tuner.c / tuner_cxd28xx.c are the TUI's tuner layer, also
// unchanged; tuner_qui.c is the QUI's HDHomeRun backend for it.
extern "C" {
#include "l1_details.h"
#include "tuner.h"
}

// =========================================================
// SAVE WORKER (ATSC 1.0)
// =========================================================
// What a restart is for, for the status line and the log
static QString counts_reason(long te, long ne, long se)
{
    QStringList parts;
    if (te > 0) parts << QString("%1 transport").arg(te);
    if (ne > 0) parts << QString("%1 network").arg(ne);
    if (se > 0) parts << QString("%1 sequence").arg(se);
    return parts.join(", ") + (parts.size() == 1 && (te + ne + se) == 1 ? " error" : " errors");
}

static QString signal_reason(const char *lock_str, int seq)
{
    if (strcmp(lock_str, "none") == 0) return "lost the lock";
    return QString("symbol quality %1%").arg(seq);
}

SaveWorker::SaveWorker(QString dev_str, QString filename, int duration, bool restart_on_err, int tuner_idx, QObject *parent)
    : QObject(parent), device_str(dev_str), file_name(filename), duration_sec(duration), restart_enabled(restart_on_err), tuner_index(tuner_idx), stop_requested(false) {}

SaveWorker::~SaveWorker() {}

void SaveWorker::request_stop() {
    stop_requested = true;
}

void SaveWorker::process() {
    // A private device handle for this thread: libhdhomerun handles are not
    // thread-safe, and the GUI thread keeps polling status on its own handle.
    struct hdhomerun_device_t *device = hdhomerun_device_create_from_str(device_str.toUtf8().constData(), NULL);
    if (!device) {
        emit finished(false, "Error: Device not connected.");
        return;
    }
    hdhomerun_device_set_tuner(device, tuner_index);

    auto parse = [](const char* s, const char* k) -> long {
        const char* f = strstr(s, k);
        return f ? strtol(f + strlen(k), NULL, 0) : 0;
    };

    // Wait (here, off the GUI thread) for the tuner to lock after the
    // restore/retune that precedes a restart. Up to 5 s, stoppable.
    for (int i = 0; i < 50 && !stop_requested; i++) {
        struct hdhomerun_tuner_status_t st;
        char *raw = NULL;
        if (hdhomerun_device_get_tuner_status(device, &raw, &st) > 0 &&
            strcmp(st.lock_str, "none") != 0 && st.symbol_error_quality >= 100) break;
        QThread::msleep(100);
    }
    if (stop_requested) {
        hdhomerun_device_destroy(device);
        emit finished(false, "Stopped.");
        return;
    }

    // Capture initial debug stats for error checking
    long start_te = 0, start_ne = 0, start_se = 0;
    char debug_path[64];
    snprintf(debug_path, sizeof(debug_path), "/tuner%d/debug", tuner_index);
    char *debug_str = NULL;

    // Always read the counters: they're reported at the end, as in the TUI
    if (hdhomerun_device_get_var(device, debug_path, &debug_str, NULL) > 0) {
        start_te = parse(debug_str, "te=");
        start_ne = parse(debug_str, "ne=");
        start_se = parse(debug_str, "se=");
    }

    if (hdhomerun_device_stream_start(device) <= 0) {
        hdhomerun_device_destroy(device);
        emit finished(false, "Error: Failed to start stream.");
        return;
    }

#ifdef _WIN32
    // Windows: open by UTF-16 name, so folders with non-English names work
    FILE *f = _wfopen(reinterpret_cast<const wchar_t *>(file_name.utf16()), L"wb");
#else
    FILE *f = fopen(QFile::encodeName(file_name).constData(), "wb");
#endif
    if (!f) {
        hdhomerun_device_stream_stop(device);
        hdhomerun_device_destroy(device);
        emit finished(false, "Error: Failed to open file.");
        return;
    }

    qint64 start_time = QDateTime::currentMSecsSinceEpoch();
    qint64 last_progress = -1000;
    qint64 last_check = 0;
    bool found_error = false;
    QString reason;   // why, if found_error
    bool write_failed = false;
    int write_errno = 0;
    unsigned long long total_bytes = 0;

    while (!stop_requested) {
        qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - start_time;
        if (elapsed >= (qint64)duration_sec * 1000) break;

        // Progress once per second
        if (elapsed - last_progress >= 1000) {
            last_progress = elapsed;
            emit progress(duration_sec - (int)(elapsed / 1000));
        }

        size_t actual_size = 0;
        uint8_t *video_data = hdhomerun_device_stream_recv(device, VIDEO_DATA_BUFFER_SIZE_1S, &actual_size);

        if (video_data && actual_size > 0) {
            if (fwrite(video_data, 1, actual_size, f) != actual_size) {
                write_failed = true;   // disk full, removed drive, ...
                write_errno = errno;
                break;
            }
            total_bytes += actual_size;
        } else {
            // stream_recv doesn't block; sleep like hdhomerun_config does
            QThread::msleep(64);
        }

        // Once per second: the error counters, and -- as for ATSC 3.0 --
        // the signal itself: after the first 2 s, losing the lock or symbol
        // quality below 100 is an error too, even before a counter moves.
        if (restart_enabled && (elapsed - last_check >= 1000)) {
            last_check = elapsed;
            if (hdhomerun_device_get_var(device, debug_path, &debug_str, NULL) > 0) {
                long cur_te = parse(debug_str, "te=");
                long cur_ne = parse(debug_str, "ne=");
                long cur_se = parse(debug_str, "se=");

                if (cur_te > start_te || cur_ne > start_ne || cur_se > start_se) {
                    found_error = true;
                    stop_requested = true;
                    reason = counts_reason(cur_te - start_te, cur_ne - start_ne, cur_se - start_se);
                }
            }
            struct hdhomerun_tuner_status_t st;
            char *raw = NULL;
            if (!found_error && elapsed >= 2000 && hdhomerun_device_get_tuner_status(device, &raw, &st) > 0 &&
                (strcmp(st.lock_str, "none") == 0 || st.symbol_error_quality < 100)) {
                found_error = true;
                stop_requested = true;
                reason = signal_reason(st.lock_str, st.symbol_error_quality);
            }
        }
    }

    if (fclose(f) != 0 && !write_failed) {   // buffered data can fail on close too
        write_failed = true;
        write_errno = errno;
    }
    hdhomerun_device_stream_stop(device);

    // Errors during the capture, for the summary
    long d_te = 0, d_ne = 0, d_se = 0;
    if (hdhomerun_device_get_var(device, debug_path, &debug_str, NULL) > 0) {
        d_te = parse(debug_str, "te=") - start_te;
        d_ne = parse(debug_str, "ne=") - start_ne;
        d_se = parse(debug_str, "se=") - start_se;
    }
    hdhomerun_device_destroy(device);

    if (write_failed) {
        emit finished(false, QString("Save stopped: couldn't write to %1 (%2).")
                             .arg(file_name, QString::fromLocal8Bit(strerror(write_errno))));
    } else if (found_error) {
        emit error_detected(file_name, reason);
    } else if (total_bytes == 0) {
        // Nothing arrived: don't leave an empty file behind
        QFile::remove(file_name);
        if (stop_requested) {
            emit finished(false, "Stopped; no data was saved.");
        } else if (restart_enabled) {
            emit error_detected(file_name, "no data from the tuner");   // treat like any other error: retry
        } else {
            emit finished(false, "Save failed: no data received from the tuner.");
        }
    } else {
        QString msg = QString("Saved %1 MB to %2 - Errors: %3 transport, %4 network, %5 sequence")
                          .arg((double)total_bytes / (1024.0*1024.0), 0, 'f', 2).arg(file_name)
                          .arg(d_te).arg(d_ne).arg(d_se);
        emit finished(true, msg);
    }
}

// =========================================================
// USB CAPTURE WORKER (cxd28xx, through the TUI's tuner layer)
// =========================================================
UsbCaptureWorker::UsbCaptureWorker(int adapter_no, int tuner_kind, bool is_atsc3, QString filename, int duration, bool restart_on_err, QObject *parent)
    : QObject(parent), adapter(adapter_no), kind(tuner_kind), atsc3(is_atsc3), file_name(filename), duration_sec(duration), restart_enabled(restart_on_err), stop_requested(false) {}

void UsbCaptureWorker::request_stop() {
    stop_requested = true;
}

void UsbCaptureWorker::process() {
    struct tuner_info info;
    memset(&info, 0, sizeof(info));
    info.kind = (enum tuner_kind)kind;
    info.tuner_index = adapter;
    snprintf(info.addr, sizeof(info.addr), "/dev/dvb/adapter%d", adapter);
    struct tuner *t = tuner_open(&info);
    if (!t) {
        emit finished(false, "Error: couldn't open the USB tuner.");
        return;
    }

    // Wait for lock after the restore/retune before a restart (up to 5 s,
    // stoppable). This also tells our handle which standard is tuned.
    struct tuner_status st;
    for (int i = 0; i < 50 && !stop_requested; i++) {
        if (tuner_get_status(t, &st) > 0 && strcmp(st.lock_str, "none") != 0 &&
            st.symbol_error_quality >= 100) break;
        QThread::msleep(100);
    }
    if (stop_requested) {
        tuner_close(t);
        emit finished(false, "Stopped.");
        return;
    }

    struct tuner_errors start_err;
    tuner_get_errors(t, &start_err);

    char err[160] = "";
    struct tuner_capture *cap = tuner_capture_start(t, atsc3 ? CAPTURE_ALP_PCAP : CAPTURE_TS, 0, "",
                                                    duration_sec, NULL, 0, err, sizeof(err));
    if (!cap) {
        tuner_close(t);
        emit finished(false, QString::fromUtf8(err));
        return;
    }

#ifdef _WIN32
    FILE *f = _wfopen(reinterpret_cast<const wchar_t *>(file_name.utf16()), L"wb");
#else
    FILE *f = fopen(QFile::encodeName(file_name).constData(), "wb");
#endif
    if (!f) {
        tuner_capture_stop(cap);
        tuner_close(t);
        emit finished(false, "Error: Failed to open file.");
        return;
    }

    static const size_t kPcapHeader = 24;   // the ALP pcap starts with its file header
    qint64 start_time = QDateTime::currentMSecsSinceEpoch();
    qint64 last_progress = -1000;
    qint64 last_check = 0;
    bool found_error = false, write_failed = false, read_failed = false, ended = false;
    QString reason;   // why, if found_error
    int write_errno = 0;
    unsigned long long total_bytes = 0;
    static uint8_t buf[65536];   // one worker at a time per process is all we run

    while (!stop_requested && !ended) {
        qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - start_time;
        if (elapsed >= (qint64)duration_sec * 1000) break;

        if (elapsed - last_progress >= 1000) {
            last_progress = elapsed;
            emit progress(duration_sec - (int)(elapsed / 1000));
        }

        bool got = false;
        for (int reads = 0; reads < 64; reads++) {
            long n = tuner_capture_read(cap, buf, sizeof(buf));
            if (n > 0) {
                got = true;
                if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
                    write_failed = true;
                    write_errno = errno;
                    break;
                }
                total_bytes += (unsigned long long)n;
            } else {
                if (n == -1) ended = true;        // the capture's time is up
                else if (n < -1) read_failed = true;
                break;
            }
        }
        if (write_failed || read_failed) break;
        if (!got) QThread::msleep(20);

        // Errors: ATSC 1.0 once a second, as the TUI checks it (its error
        // counters catch anything in between); ATSC 3.0, with no counters,
        // every 250 ms, as often as the tuner layer refreshes its status
        if (restart_enabled && elapsed - last_check >= (atsc3 ? 250 : 1000)) {
            last_check = elapsed;
            if (atsc3) {
                if (elapsed >= 2000 && tuner_get_status(t, &st) > 0 && st.symbol_error_quality < 100) {
                    found_error = true;
                    reason = signal_reason(st.lock_str, st.symbol_error_quality);
                    break;
                }
            } else {
                // The stream's error counts, and (as for 3.0) the signal itself
                struct tuner_errors e;
                tuner_get_errors(t, &e);
                if (e.transport > start_err.transport || e.network > start_err.network ||
                    e.sequence > start_err.sequence) {
                    found_error = true;
                    reason = counts_reason((long)(e.transport - start_err.transport), (long)(e.network - start_err.network),
                                           (long)(e.sequence - start_err.sequence));
                    break;
                }
                if (elapsed >= 2000 && tuner_get_status(t, &st) > 0 &&
                    (strcmp(st.lock_str, "none") == 0 || st.symbol_error_quality < 100)) {
                    found_error = true;
                    reason = signal_reason(st.lock_str, st.symbol_error_quality);
                    break;
                }
            }
        }
    }

    if (fclose(f) != 0 && !write_failed) {
        write_failed = true;
        write_errno = errno;
    }
    tuner_capture_stop(cap);
    struct tuner_errors end_err;
    tuner_get_errors(t, &end_err);
    tuner_close(t);

    unsigned long long payload = atsc3 ? (total_bytes > kPcapHeader ? total_bytes - kPcapHeader : 0) : total_bytes;
    double mb = (double)total_bytes / (1024.0 * 1024.0);

    if (write_failed) {
        emit finished(false, QString("Save stopped: couldn't write to %1 (%2).")
                             .arg(file_name, QString::fromLocal8Bit(strerror(write_errno))));
    } else if (read_failed) {
        // Unplugged, or another program is reading the tuner's ALP stream
        emit finished(false, QString("Save stopped: the USB tuner stopped sending data. Partial file: %1").arg(file_name));
    } else if (found_error) {
        emit error_detected(file_name, reason);
    } else if (payload == 0) {
        QFile::remove(file_name);
        if (stop_requested) {
            emit finished(false, "Stopped; no data was saved.");
        } else if (restart_enabled) {
            emit error_detected(file_name, "no data from the tuner");
        } else {
            emit finished(false, "Save failed: no data received from the tuner.");
        }
    } else if (atsc3) {
        emit finished(true, QString("Saved %1 MB to %2").arg(mb, 0, 'f', 2).arg(file_name));
    } else {
        emit finished(true, QString("Saved %1 MB to %2 - Errors: %3 transport, %4 network, %5 sequence")
                            .arg(mb, 0, 'f', 2).arg(file_name)
                            .arg(end_err.transport - start_err.transport)
                            .arg(end_err.network - start_err.network)
                            .arg(end_err.sequence - start_err.sequence));
    }
}

// =========================================================
// CAPTURE SESSION
// =========================================================

CaptureSession::CaptureSession(const CaptureRequest &request, QObject *parent)
    : QObject(parent), req(request)
{
    nam = new QNetworkAccessManager(this);

    atsc3_monitor_timer = new QTimer(this);
    connect(atsc3_monitor_timer, &QTimer::timeout, this, &CaptureSession::check_atsc3_status);

    countdown_timer = new QTimer(this);
    countdown_timer->setInterval(250);   // smooth second rollover
    connect(countdown_timer, &QTimer::timeout, this, &CaptureSession::update_atsc3_countdown);

    restart_timer = new QTimer(this);
    restart_timer->setSingleShot(true);
    connect(restart_timer, &QTimer::timeout, this, [this]() {
        if (!active) return;
        // Restart on the same path the capture started on
        if (req.atsc3) start_atsc3_save();
        else start_atsc1_save();
    });

    // Our own control connection (creating it doesn't touch the network).
    // A USB tuner is reached through req.usb_host instead.
    QString dev_str = req.connect_string();
    if (!req.is_usb() && !dev_str.isEmpty()) {
        dev = hdhomerun_device_create_from_str(dev_str.toUtf8().constData(), NULL);
        if (dev) hdhomerun_device_set_tuner(dev, req.tuner);
    }
}

CaptureSession::~CaptureSession()
{
    if (active) {
        // The owner is going away: wind down (freeing and retuning the
        // tuner) without calling back into it.
        blockSignals(true);
        stop();
    }
    teardown_atsc3_transfer();
    cleanup_atsc1_worker();
    if (dev) hdhomerun_device_destroy(dev);
}

void CaptureSession::start()
{
    if (active) return;
    active = true;
    save_attempts = 0;
    plp_lock_checks = 0;
    emit countdown(-1);
    if (req.atsc3) start_atsc3_save();
    else start_atsc1_save();
}

void CaptureSession::stop()
{
    finish(Stopped, QString());
}

void CaptureSession::status_update(const TunerSnapshot &snap)
{
    last_snapshot = snap;
    // ATSC 3.0 has no error counters to fall back on, so every reading is
    // judged as it arrives (the owner reads every 250 ms during a 3.0
    // capture); the 1 s timer is left for the no-clean-lock timeout.
    if (active && req.atsc3 && atsc3_monitor_timer->isActive()) check_atsc3_status();
}

void CaptureSession::finish(Outcome outcome, const QString &message,
                            const QString &alert_text, bool alert_critical)
{
    if (!active) return;   // already over

    teardown_atsc3_transfer();
    restart_timer->stop();
    cleanup_atsc1_worker();

    QString taken_by;
    if (req.atsc3) taken_by = release_tuner_from_http();

    // Tune back as the TUI does -- unless someone else has the tuner now,
    // in which case retuning it would fail (and isn't ours to do).
    if (taken_by.isEmpty()) restore_tuner_state();

    active = false;

    QString msg = message;
    if (msg.isEmpty()) {
        msg = taken_by.isEmpty() ? QString("Save stopped/finished.")
                                 : QString("Save stopped. Tuner %1 is now in use by %2.")
                                       .arg(req.tuner).arg(taken_by);
    }
    emit finished(outcome, msg);
    if (!alert_text.isEmpty()) emit alert(alert_text, alert_critical);
}

void CaptureSession::teardown_atsc3_transfer() {
    atsc3_monitor_timer->stop();
    countdown_timer->stop();

    if (current_reply) {
        current_reply->disconnect();
        current_reply->abort();
        current_reply->deleteLater();
        current_reply = nullptr;
    }
    if (save_file) {
        save_file->close();
        delete save_file;
        save_file = nullptr;
    }
}

// Single owner for the worker and its thread: stops, joins and deletes both.
void CaptureSession::cleanup_atsc1_worker() {
    if (!worker_thread) return;
    if (save_worker) save_worker->request_stop();
    if (usb_worker) usb_worker->request_stop();
    worker_thread->quit();
    worker_thread->wait();
    delete save_worker;
    save_worker = nullptr;
    delete usb_worker;
    usb_worker = nullptr;
    delete worker_thread;
    worker_thread = nullptr;
}

// The TUI's restore_and_exit: re-tune to the original channel string.
// Non-blocking: the status poller shows the lock as it comes in, an ATSC 1.0
// restart waits for lock inside the worker thread, and an ATSC 3.0 HTTP
// request tunes the tuner itself.
void CaptureSession::restore_tuner_state() {
    if (req.is_usb()) {
        // Tunes only if it isn't there already (the tuner layer checks)
        QByteArray spec = req.original_channel.toUtf8();
        if (req.usb_host && !spec.isEmpty())
            req.usb_host->with_usb_tuner([&spec](struct tuner *t) { tuner_set_channel(t, spec.constData()); });
        return;
    }
    if (!dev) return;

    if (req.original_channel.isEmpty()) {
        QString target_path = QString("/tuner%1/target").arg(req.tuner);
        hdhomerun_device_set_var(dev, target_path.toStdString().c_str(), "none", NULL, NULL);
        return;
    }
    hdhomerun_device_set_tuner_channel(dev, req.original_channel.toStdString().c_str());
}

// An HTTP stream from port 5004 holds the tuner's lockkey. After we abort the
// request the device can keep holding it, so the next request for that same
// tuner gets "503 Service Unavailable". "lockkey force" frees it immediately.
//
// Only force it free if the lock is ours: /tunerN/lockkey reports "none" or
// the address of the client holding the lock. If a DVR or another app has
// taken the tuner, leave it alone and return that client's address.
// If the reply isn't an address we recognise, fall back to forcing it free,
// since that's what fixed the 503s.
QString CaptureSession::release_tuner_from_http() {
    if (!dev) return QString();   // (USB tuners have no HTTP stream to free)

    QString holder = read_tuner_var(dev, req.tuner, "lockkey").trimmed();
    QHostAddress holder_addr(holder);
    QString me = local_ip_toward(req.device_ip);

    if (holder.isEmpty() || holder.compare("none", Qt::CaseInsensitive) == 0) {
        // Not locked: nothing to free
    } else if (!holder_addr.isNull() && !me.isEmpty() && !holder_addr.isEqual(QHostAddress(me))) {
        qDebug() << "Tuner" << req.tuner << "is locked by" << holder
                 << "(this PC is" << me << ") - not forcing it free.";
        return holder;
    } else {
        if (hdhomerun_device_tuner_lockkey_force(dev) <= 0) {
            qDebug() << "lockkey force failed on tuner" << req.tuner;
        }
    }

    QString target_path = QString("/tuner%1/target").arg(req.tuner);
    hdhomerun_device_set_var(dev, target_path.toStdString().c_str(), "none", NULL, NULL);
    return QString();
}

QString CaptureSession::read_plpinfo() {
    if (!req.is_usb()) return read_tuner_var(dev, req.tuner, "plpinfo");
    QString text;
    if (req.usb_host) req.usb_host->with_usb_tuner([&text](struct tuner *t) {
        const char *s = NULL;
        if (tuner_get_plpinfo(t, &s) > 0 && s) text = QString::fromUtf8(s);
    });
    return text;
}

QString CaptureSession::read_streaminfo() {
    if (!req.is_usb()) return read_tuner_var(dev, req.tuner, "streaminfo");
    QString text;
    if (req.usb_host) req.usb_host->with_usb_tuner([&text](struct tuner *t) {
        const char *s = NULL;
        if (tuner_get_streaminfo(t, &s) > 0 && s) text = QString::fromUtf8(s);
    });
    return text;
}

long CaptureSession::get_stream_id_value(bool is_atsc3) {
    QByteArray info = (is_atsc3 ? read_plpinfo() : read_streaminfo()).toUtf8();
    if (info.isEmpty()) return -999;
    return parse_status_value(info.constData(), is_atsc3 ? "bsid=" : "tsid=");
}

// --- ATSC 3.0 ---

// Retries until it succeeds or Stop (no attempt limit, as in the TUI).
void CaptureSession::perform_auto_restart() {
    teardown_atsc3_transfer();
    cleanup_atsc1_worker();   // a USB tuner's ALP capture runs on a worker
    remove_capture_files();

    // Free the tuner from the aborted HTTP stream (avoids 503 on retry),
    // then restore state to clear hardware buffers (TUI logic). If another
    // client has taken the tuner, a retry can't succeed: give up instead.
    if (out_of_attempts()) return;

    QString taken_by = release_tuner_from_http();
    if (!taken_by.isEmpty()) {
        QString msg = QString("Capture stopped: tuner %1 is now in use by %2.")
                          .arg(req.tuner).arg(taken_by);
        finish(Failed, msg, msg, false);
        return;
    }
    restore_tuner_state();

    // Back off a little more on each attempt -- 2, 4, 6, 8 s -- then
    // hold at 10 s, so a long run of retries doesn't hammer the device.
    int delay_ms = qMin(2000 * save_attempts, 10000);
    emit status_message(QString("Restarting capture in %1 s (attempt %2)...")
                        .arg(delay_ms / 1000).arg(save_attempts + 1));
    emit countdown(-1);

    restart_timer->start(delay_ms);
}

bool CaptureSession::out_of_attempts() {
    if (req.max_attempts <= 0 || save_attempts < req.max_attempts) return false;
    finish(Failed, QString("Gave up after %1 tries: every capture had errors.").arg(save_attempts));
    return true;
}

void CaptureSession::start_atsc3_save() {
    save_attempts++;

    // Settle the parameters on the first attempt; restarts reuse them
    if (save_attempts == 1) {
        cached_duration = req.duration_sec;
        if (cached_duration <= 0) cached_duration = 30;

        cached_format = req.atsc3_format.isEmpty() ? QString("dbg") : req.atsc3_format;
        cached_is_pcap = cached_format.endsWith("pcap");

        cached_plp_str = "";
        for (int p : req.plps) cached_plp_str += QString("p%1").arg(p);

        // None chosen: the PLPs that are locked right now
        if (cached_plp_str.isEmpty()) {
            QString pi = read_plpinfo();
            if (!pi.isEmpty()) {
                QStringList lines = pi.split('\n');
                for (const QString &line : lines) {
                    if (line.contains("lock=1")) {
                        int id = line.split(':').first().toInt();
                        cached_plp_str += QString("p%1").arg(id);
                    }
                }
            }
        }
    }

    // Wait for every requested PLP to lock before starting, as the TUI does:
    // up to 3 more checks, 1 s apart (on a timer, so the window stays usable).
    if (req.wait_for_plps) {
        QSet<int> wanted;
        for (const QString &id : cached_plp_str.split('p', Qt::SkipEmptyParts)) wanted.insert(id.toInt());

        QSet<int> locked;
        QString pi = read_plpinfo();
        for (const QString &line : pi.split('\n')) {
            int colon = line.indexOf(':');
            bool ok = false;
            int id = (colon > 0) ? line.left(colon).trimmed().toInt(&ok) : -1;
            if (ok && line.contains("lock=1")) locked.insert(id);
        }
        int locked_wanted = (wanted & locked).size();

        if (wanted.isEmpty() || locked_wanted < wanted.size()) {
            if (plp_lock_checks < 3) {
                plp_lock_checks++;
                save_attempts--;   // not an attempt yet
                emit status_message(wanted.isEmpty()
                    ? QString("No locked PLPs yet, retrying... (%1/3)").arg(plp_lock_checks)
                    : QString("Waiting for all PLPs to lock (%1/%2)... (%3/3)")
                          .arg(locked_wanted).arg(wanted.size()).arg(plp_lock_checks));
                restart_timer->start(1000);   // comes back here; Stop cancels it
                return;
            }
            finish(Failed, wanted.isEmpty() ? "No locked PLPs found for the ATSC 3.0 capture."
                                            : "Could not lock all requested PLPs. Capture not started.");
            return;
        }
        plp_lock_checks = 0;
    }

    // Frequency from the original channel string, for the file name and URL
    QString freq_part = "0";
    if (!req.original_channel.isEmpty()) {
        QStringList parts = req.original_channel.split(':');
        if (parts.size() > 1) freq_part = parts[1];
    }
    QString raw_freq = freq_part;

    // Channel number instead of frequency, for a cleaner file name
    bool ok;
    long freq_val = freq_part.toLong(&ok);
    if (ok && freq_val > 1000000) {
        int ch = req.channel_map.frequency_to_channel(freq_val);
        if (ch > 0) freq_part = QString::number(ch);
    }

    // Same name as the TUI: rf<ch>-bsid<id>-<plps>-<time>.<ext>. The ID is the
    // BSID, else the TSID, else 0 -- also as the TUI does it.
    long id = get_stream_id_value(true);
    if (id == -999) id = get_stream_id_value(false);
    if (id == -999) id = 0;

    QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    QString ext = cached_is_pcap ? ".pcap" : ".dbg";
    QString file_only = QString("rf%1-bsid%2-%3-%4%5").arg(freq_part).arg(id).arg(cached_plp_str).arg(timestamp).arg(ext);

    current_save_filename = QDir(req.save_directory).filePath(file_only);

    if (req.is_usb()) {
        // ALP pcap of the PLPs the demod is decoding, on a worker thread,
        // which also watches for errors. Details .txt first, as below.
        write_l1_sidecar();
        usb_worker = new UsbCaptureWorker(req.usb_adapter, req.usb_kind, true, current_save_filename, cached_duration, req.restart_on_error);
        start_worker(usb_worker, true);
        emit status_message(QString("Saving ATSC 3.0 to %1...").arg(current_save_filename));
        return;
    }

    QString url_str = QString("http://%1:5004/tuner%2/ch%3%4?format=%5&duration=%6")
                          .arg(req.device_ip)
                          .arg(req.tuner)
                          .arg(raw_freq)
                          .arg(cached_plp_str)
                          .arg(cached_format)
                          .arg(cached_duration);

    qDebug() << "Saving URL:" << url_str;

    teardown_atsc3_transfer();

    save_file = new QFile(current_save_filename);
    if (!save_file->open(QIODevice::WriteOnly)) {
        finish(Failed, QString(), "Could not open file for writing.", true);
        return;
    }

    // The .txt goes first: the HTTP request below makes the device retune,
    // and for a moment PLP info and the L1 string aren't available.
    write_l1_sidecar();

    QNetworkRequest request{QUrl(url_str)};
    // Mandatory for the device to release the lock immediately on finish/abort
    request.setRawHeader("Connection", "close");

    current_reply = nam->get(request);

    connect(current_reply, &QNetworkReply::readyRead, this, &CaptureSession::handle_atsc3_readyRead);
    connect(current_reply, &QNetworkReply::finished, this, &CaptureSession::handle_atsc3_save_finished);

    emit status_message(QString("Saving ATSC 3.0 to %1...").arg(current_save_filename));

    // The HTTP request makes the device retune, so the signal looks bad for
    // the first second or two. check_atsc3_status() waits for a clean lock
    // before it starts treating drops as errors.
    atsc3_save_started_ms = QDateTime::currentMSecsSinceEpoch();
    atsc3_seen_good = false;
    if (req.restart_on_error) {
        atsc3_monitor_timer->start(1000);
    }

    countdown_end_ms = atsc3_save_started_ms + (qint64)cached_duration * 1000;
    update_atsc3_countdown();
    countdown_timer->start();
}

void CaptureSession::handle_atsc3_readyRead() {
    if (!current_reply || !save_file) return;
    // Don't write an HTTP error page (e.g. a 503 body) into the capture file.
    int http_status = current_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (http_status != 0 && http_status != 200) return;

    QByteArray data = current_reply->readAll();
    if (data.isEmpty()) return;
    if (save_file->write(data) != data.size()) {
        // Disk full, removed drive, etc. Keep what was written and stop.
        QString why = save_file->errorString();
        QString name = current_save_filename;
        finish(Failed, QString("Save stopped: couldn't write to %1 (%2).").arg(name, why),
               QString("Couldn't write to %1:\n%2").arg(name, why), true);
    }
}

void CaptureSession::handle_atsc3_save_finished() {
    if (!active || !current_reply) return;

    QNetworkReply::NetworkError err = current_reply->error();
    int http_status = current_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

    if (err == QNetworkReply::NoError) {
        handle_atsc3_readyRead();   // drain anything left in the buffer
        if (!active || !save_file) return;   // a write error already ended it

        qint64 bytes = save_file->size();
        if (bytes == 0) {
            // The device closed the stream without sending anything
            qDebug() << "ATSC 3.0 save: no data received.";
            if (req.restart_on_error) {
                perform_auto_restart();
                return;
            }
            teardown_atsc3_transfer();
            remove_capture_files();
            finish(Failed, "Save failed: no data received from the tuner.");
            return;
        }

        finish(Completed, QString("Saved %1 MB to %2")
                              .arg((double)bytes / (1024.0*1024.0), 0, 'f', 2)
                              .arg(current_save_filename));
        return;
    }

    // Log what the device actually said -- HDHomeRun puts the reason in the body.
    QString reason = current_reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString();
    QString body = QString::fromUtf8(current_reply->readAll()).trimmed().left(200);
    qDebug() << "Network Error during save:" << err << "HTTP" << http_status << reason << body;

    if (req.restart_on_error) {
        perform_auto_restart();
        return;
    }

    QString msg = QString("Download Error: %1").arg(current_reply->errorString());
    if (!body.isEmpty()) msg += " (" + body + ")";
    teardown_atsc3_transfer();   // close the file before deleting it
    remove_capture_files();
    finish(Failed, msg);
}

// Runs for every status reading during an ATSC 3.0 capture when Restart on
// Error is on (and once a second besides). Never blocks.
void CaptureSession::check_atsc3_status() {
    if (!active || !req.atsc3) return;

    const TunerSnapshot &snap = last_snapshot;
    // Only trust a reading taken after this attempt's request went out
    if (!snap.ok || snap.timestamp_ms < atsc3_save_started_ms) return;

    qint64 since_start = QDateTime::currentMSecsSinceEpoch() - atsc3_save_started_ms;
    bool locked = strcmp(snap.status.lock_str, "none") != 0;
    bool clean = locked && snap.status.symbol_error_quality >= 100;

    if (!atsc3_seen_good) {
        // Grace period: the HTTP request retunes the tuner, so wait for the
        // first clean reading before counting anything as an error.
        if (clean) {
            atsc3_seen_good = true;
            qDebug() << "ATSC 3.0 save: clean lock after" << since_start << "ms";
        } else if (since_start > 10000) {
            qDebug() << "ATSC 3.0 save: no clean lock within 10 s.";
            perform_auto_restart();
        }
        return;
    }

    if (!clean) {
        qDebug() << "Signal Quality Drop Detected during Save. seq =" << snap.status.symbol_error_quality
                 << "lock =" << snap.status.lock_str;
        perform_auto_restart();
    }
}

void CaptureSession::update_atsc3_countdown()
{
    if (!active || !req.atsc3) { countdown_timer->stop(); return; }
    qint64 left_ms = countdown_end_ms - QDateTime::currentMSecsSinceEpoch();
    int left = left_ms > 0 ? (int)((left_ms + 999) / 1000) : 0;   // round up
    emit countdown(left);
}

// "rf33-p0p1-20261113-150400.pcap" -> "rf33-p0p1-20261113-150400.txt"
QString CaptureSession::l1_sidecar_filename() const
{
    if (current_save_filename.isEmpty()) return QString();
    QFileInfo fi(current_save_filename);
    return fi.dir().filePath(fi.completeBaseName() + ".txt");
}

// Writes the same details .txt the TUI saves with its captures (PLP info with
// required SNR, IDs, the full L1 parse and the raw L1 string), using the TUI's
// save_atsc3_details_auto() from l1_details.c. Uses its own connection.
void CaptureSession::write_l1_sidecar()
{
    // It replaces the capture's extension with .txt -- same as l1_sidecar_filename()
    QByteArray fname = QFile::encodeName(current_save_filename);

    if (req.is_usb()) {
        int rc = -1;
        if (req.usb_host) req.usb_host->with_usb_tuner([&rc, &fname](struct tuner *t) {
            rc = save_atsc3_details_auto(t, fname.constData());
        });
        if (rc != 0) qDebug() << "Details .txt: not written (no PLP info from the tuner?)";
        return;
    }

    // HDHomeRun: through the tuner layer (tuner_qui.c), which l1_details.c
    // is written for. It's a connection of its own.
    struct tuner_info info;
    memset(&info, 0, sizeof(info));
    info.kind = TUNER_KIND_HDHR;
    info.tuner_index = req.tuner;
    snprintf(info.addr, sizeof(info.addr), "%s", req.connect_string().toUtf8().constData());
    struct tuner *t = tuner_open(&info);
    if (!t) {
        qDebug() << "Details .txt: couldn't open a connection to the tuner.";
        return;
    }
    if (save_atsc3_details_auto(t, fname.constData()) != 0) {
        qDebug() << "Details .txt: not written (no PLP info from the tuner?)";
    }
    tuner_close(t);
}

void CaptureSession::remove_capture_files()
{
    if (current_save_filename.isEmpty()) return;
    QFile::remove(current_save_filename);
    QString txt = l1_sidecar_filename();
    if (!txt.isEmpty()) QFile::remove(txt);
}

// --- ATSC 1.0 ---

void CaptureSession::start_atsc1_save() {
    save_attempts++;

    int duration = req.duration_sec;
    if (duration <= 0) duration = 30;

    QString freq_part = "0";
    if (!req.original_channel.isEmpty()) {
        // Handle standard "auto:33" or "ch33" formats
        if (req.original_channel.contains(":")) {
            freq_part = req.original_channel.split(':').value(1, "0");
        } else if (req.original_channel.startsWith("ch")) {
            freq_part = req.original_channel.mid(2);
        }
    }

    bool ok;
    long freq_val = freq_part.toLong(&ok);
    if (ok && freq_val > 1000000) {
        int ch = req.channel_map.frequency_to_channel(freq_val);
        if (ch > 0) freq_part = QString::number(ch);
    }

    long id = get_stream_id_value(false);
    if (id == -999) id = 0;   // as the TUI names it when there's no TSID

    QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    QString file_only = QString("rf%1-tsid%2-%3.ts").arg(freq_part).arg(id).arg(timestamp);

    current_save_filename = QDir(req.save_directory).filePath(file_only);

    cleanup_atsc1_worker();   // never leave a previous worker behind

    if (req.is_usb()) {
        usb_worker = new UsbCaptureWorker(req.usb_adapter, req.usb_kind, false, current_save_filename, duration, req.restart_on_error);
        start_worker(usb_worker, false);
    } else {
        save_worker = new SaveWorker(req.connect_string(), current_save_filename, duration, req.restart_on_error, req.tuner);
        start_worker(save_worker, false);
    }
    emit status_message(QString("Saving ATSC 1.0 to %1...").arg(current_save_filename));
}

// Starts a SaveWorker or UsbCaptureWorker on its own thread. Errors restart
// the capture: as ATSC 3.0 (perform_auto_restart, with its backoff) or 1.0.
void CaptureSession::start_worker(QObject *worker, bool atsc3_errors_restart)
{
    worker_thread = new QThread;
    worker->moveToThread(worker_thread);
    auto progress = [this](int remaining) { if (active) emit countdown(remaining); };

    if (auto *w = qobject_cast<SaveWorker *>(worker)) {
        connect(worker_thread, &QThread::started, w, &SaveWorker::process);
        connect(w, &SaveWorker::finished, this, &CaptureSession::handle_atsc1_worker_finished);
        connect(w, &SaveWorker::error_detected, this, &CaptureSession::handle_atsc1_worker_error);
        connect(w, &SaveWorker::progress, this, progress);
    } else if (auto *u = qobject_cast<UsbCaptureWorker *>(worker)) {
        connect(worker_thread, &QThread::started, u, &UsbCaptureWorker::process);
        connect(u, &UsbCaptureWorker::finished, this, &CaptureSession::handle_atsc1_worker_finished);
        if (atsc3_errors_restart) {
            connect(u, &UsbCaptureWorker::error_detected, this, [this](QString, QString reason) {
                if (!active) return;
                qDebug().noquote() << "USB tuner: error during the ATSC 3.0 capture:" << reason;
                perform_auto_restart();
            });
        } else {
            connect(u, &UsbCaptureWorker::error_detected, this, &CaptureSession::handle_atsc1_worker_error);
        }
        connect(u, &UsbCaptureWorker::progress, this, progress);
    }
    // No deleteLater: cleanup_atsc1_worker() owns deletion.
    worker_thread->start();
}

void CaptureSession::handle_atsc1_worker_finished(bool success, QString msg) {
    // A queued 'finished' can arrive after Stop already cleaned up. Ignore it then.
    if (!active) return;
    finish(success ? Completed : Failed, msg);
}

void CaptureSession::handle_atsc1_worker_error(QString filename, QString reason) {
    if (!active) return;
    qDebug().noquote() << "Capture error:" << reason;
    QFile::remove(filename);

    // Retries until it succeeds or Stop (no attempt limit, as in the TUI),
    // unless the request sets one
    cleanup_atsc1_worker();
    if (out_of_attempts()) return;

    // TUI logic: restore state to clear hardware buffers
    restore_tuner_state();

    emit status_message(QString("Error detected (%1). Restarting capture (attempt %2)...").arg(reason).arg(save_attempts + 1));
    emit countdown(-1);

    restart_timer->start(2000);
}
