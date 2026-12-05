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
extern "C" {
#include "l1_details.h"
}
#include "tuner.h"

// =========================================================
// SAVE WORKER (ATSC 1.0)
// =========================================================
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

        // Check the error counters once per second
        if (restart_enabled && (elapsed - last_check >= 1000)) {
            last_check = elapsed;
            if (hdhomerun_device_get_var(device, debug_path, &debug_str, NULL) > 0) {
                long cur_te = parse(debug_str, "te=");
                long cur_ne = parse(debug_str, "ne=");
                long cur_se = parse(debug_str, "se=");

                if (cur_te > start_te || cur_ne > start_ne || cur_se > start_se) {
                    found_error = true;
                    stop_requested = true;
                }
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
        emit error_detected(file_name);
    } else if (total_bytes == 0) {
        // Nothing arrived: don't leave an empty file behind
        QFile::remove(file_name);
        if (stop_requested) {
            emit finished(false, "Stopped; no data was saved.");
        } else if (restart_enabled) {
            emit error_detected(file_name);   // treat like any other error: retry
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

    // Our own control connection (creating it doesn't touch the network)
    QString dev_str = req.connect_string();
    if (!dev_str.isEmpty()) {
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
    worker_thread->quit();
    worker_thread->wait();
    delete save_worker;
    save_worker = nullptr;
    delete worker_thread;
    worker_thread = nullptr;
}

// The TUI's restore_and_exit: re-tune to the original channel string.
// Non-blocking: the status poller shows the lock as it comes in, an ATSC 1.0
// restart waits for lock inside the worker thread, and an ATSC 3.0 HTTP
// request tunes the tuner itself.
void CaptureSession::restore_tuner_state() {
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
    if (!dev) return QString();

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

long CaptureSession::get_stream_id_value(bool is_atsc3) {
    QByteArray info = read_tuner_var(dev, req.tuner, is_atsc3 ? "plpinfo" : "streaminfo").toUtf8();
    if (info.isEmpty()) return -999;
    return parse_status_value(info.constData(), is_atsc3 ? "bsid=" : "tsid=");
}

// --- ATSC 3.0 ---

// Retries until it succeeds or Stop (no attempt limit, as in the TUI).
void CaptureSession::perform_auto_restart() {
    teardown_atsc3_transfer();
    remove_capture_files();

    // Free the tuner from the aborted HTTP stream (avoids 503 on retry),
    // then restore state to clear hardware buffers (TUI logic). If another
    // client has taken the tuner, a retry can't succeed: give up instead.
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
            QString pi = read_tuner_var(dev, req.tuner, "plpinfo");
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
    {
        QSet<int> wanted;
        for (const QString &id : cached_plp_str.split('p', Qt::SkipEmptyParts)) wanted.insert(id.toInt());

        QSet<int> locked;
        QString pi = read_tuner_var(dev, req.tuner, "plpinfo");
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

// Runs once a second during an ATSC 3.0 capture when Restart on Error is on.
// Uses the latest status reading, so it never blocks.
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
    struct hdhomerun_device_t *sdev =
        hdhomerun_device_create_from_str(req.connect_string().toUtf8().constData(), NULL);
    if (!sdev) {
        qDebug() << "Details .txt: couldn't open a connection to the tuner.";
        return;
    }
    hdhomerun_device_set_tuner(sdev, req.tuner);
    struct tuner t = { sdev, req.tuner };

    // It replaces the capture's extension with .txt -- same as l1_sidecar_filename()
    QByteArray fname = QFile::encodeName(current_save_filename);
    if (save_atsc3_details_auto(&t, fname.constData()) != 0) {
        qDebug() << "Details .txt: not written (no PLP info from the tuner?)";
    }
    hdhomerun_device_destroy(sdev);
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

    worker_thread = new QThread;
    save_worker = new SaveWorker(req.connect_string(), current_save_filename, duration, req.restart_on_error, req.tuner);
    save_worker->moveToThread(worker_thread);

    connect(worker_thread, &QThread::started, save_worker, &SaveWorker::process);
    connect(save_worker, &SaveWorker::finished, this, &CaptureSession::handle_atsc1_worker_finished);
    connect(save_worker, &SaveWorker::error_detected, this, &CaptureSession::handle_atsc1_worker_error);
    connect(save_worker, &SaveWorker::progress, this, [this](int remaining) {
        if (active) emit countdown(remaining);
    });
    // No deleteLater: cleanup_atsc1_worker() owns deletion.

    worker_thread->start();
    emit status_message(QString("Saving ATSC 1.0 to %1...").arg(current_save_filename));
}

void CaptureSession::handle_atsc1_worker_finished(bool success, QString msg) {
    // A queued 'finished' can arrive after Stop already cleaned up. Ignore it then.
    if (!active) return;
    finish(success ? Completed : Failed, msg);
}

void CaptureSession::handle_atsc1_worker_error(QString filename) {
    if (!active) return;
    QFile::remove(filename);

    // Retries until it succeeds or Stop (no attempt limit, as in the TUI)
    cleanup_atsc1_worker();

    // TUI logic: restore state to clear hardware buffers
    restore_tuner_state();

    emit status_message(QString("Error detected. Restarting capture (attempt %1)...").arg(save_attempts + 1));
    emit countdown(-1);

    restart_timer->start(2000);
}
