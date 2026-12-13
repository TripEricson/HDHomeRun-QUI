/*
 * capture_session.h
 *
 * One capture on one tuner, start to finish: ATSC 1.0 transport streams
 * (read on a worker thread) and ATSC 3.0 DBG/PCAP captures (over HTTP),
 * with the TUI's file names, the details .txt for 3.0, waiting for PLPs to
 * lock, and unlimited restarts on errors. USB tuners on the cxd28xx driver
 * (Linux) capture through the TUI's tuner layer instead: MPEG-TS for 1.0,
 * ALP pcap for 3.0, read on a worker thread.
 * Part of hdhr_core, the code shared by the HDHomeRun Qt tools.
 *
 * A CaptureSession doesn't touch the UI: it reports through its signals,
 * and the owner shows them however it likes.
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

#ifndef CAPTURE_SESSION_H
#define CAPTURE_SESSION_H

#include "hdhr_common.h"
#include "channel_map.h"
#include "status_poller.h"
#include <QList>
#include <QObject>
#include <QString>
#include <atomic>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QThread;
class QTimer;

// --- Worker for ATSC 1.0 captures: runs on its own thread with its own
// device handle, so it never shares a control socket with the GUI thread. ---
class SaveWorker : public QObject {
    Q_OBJECT
public:
    // dev_str is the device IP (or device ID); tuner_idx selects the tuner.
    explicit SaveWorker(QString dev_str, QString filename, int duration, bool restart_on_err, int tuner_idx, QObject *parent = nullptr);
    ~SaveWorker();
    void request_stop();

public slots:
    void process();

signals:
    void finished(bool success, QString message);
    void error_detected(QString filename, QString reason);   // the owner restarts the capture
    void progress(int seconds_remaining);

private:
    QString device_str;
    QString file_name;
    int duration_sec;
    bool restart_enabled;
    int tuner_index;
    std::atomic<bool> stop_requested;
};

// --- Worker for USB tuner captures (cxd28xx; the TUI's tuner layer):
// MPEG-TS (ATSC 1.0) or ALP pcap (ATSC 3.0). Opens its own handle on the
// tuner (read-only, since the status poller holds it), as the TUI's
// capture code reads it: TS errors from the stream, and on both standards
// a lost lock or symbol quality below 100 counts as an error after the
// first 2 s (checked every 250 ms for ATSC 3.0, every second for 1.0). ---
class UsbCaptureWorker : public QObject {
    Q_OBJECT
public:
    explicit UsbCaptureWorker(int adapter, int kind, bool atsc3, QString filename, int duration, bool restart_on_err, QObject *parent = nullptr);
    void request_stop();

public slots:
    void process();

signals:
    void finished(bool success, QString message);
    void error_detected(QString filename, QString reason);
    void progress(int seconds_remaining);

private:
    int adapter;
    int kind;                     // tuner_kind (tuner.h)
    bool atsc3;
    QString file_name;
    int duration_sec;
    bool restart_enabled;
    std::atomic<bool> stop_requested;
};

// --- What to capture ---
struct CaptureRequest {
    QString device_ip;            // HTTP captures (3.0) need the address
    QString device_id;            // used to connect if there's no address
    int tuner = 0;
    QString save_directory;
    int duration_sec = 30;
    bool restart_on_error = true;
    int max_attempts = 0;         // restarts give up after this many tries (0 = never, as in the TUI)

    // The tuner's channel string when the capture starts ("auto:33",
    // "atsc3:593000000:0+1", ...). Restarts and the end of the capture tune
    // back to exactly this, PLPs included, as the TUI does.
    QString original_channel;
    bool atsc3 = false;           // locked to ATSC 3.0 (else a 1.0 transport stream)

    // ATSC 3.0 only
    QString atsc3_format = "dbg"; // "dbg", "alp-pcap" or "ipv4-pcap" (models that report dBm)
    QList<int> plps;              // PLPs to capture; empty = the ones locked when it starts
    bool wait_for_plps = true;    // wait (up to 3 s) for all of them to lock before starting;
                                  // off when the caller has already checked the lock itself

    ChannelMap channel_map;       // turns the frequency into "rfNN" for the file name

    // USB tuner: its /dev/dvb adapter number and kind, and the status
    // poller whose thread has it open (for PLP info, the .txt and retuning).
    // ATSC 3.0 captures from it are always ALP pcap.
    int usb_adapter = -1;
    int usb_kind = 0;             // its tuner_kind (tuner.h): cxd28xx or standard DVB driver
    StatusPoller *usb_host = nullptr;
    bool is_usb() const { return usb_adapter >= 0; }

    QString connect_string() const { return !device_ip.isEmpty() ? device_ip : device_id; }
};

class CaptureSession : public QObject {
    Q_OBJECT
public:
    enum Outcome { Completed, Stopped, Failed };

    explicit CaptureSession(const CaptureRequest &request, QObject *parent = nullptr);
    ~CaptureSession();   // stops a running capture (tuning back), without signals

    void start();
    void stop();         // e.g. the Stop button: ends the capture, keeps what's saved

    // Feed it the status poller's readings while it runs: an ATSC 3.0
    // capture judges each one for signal drops (Restart on Error), so read
    // the tuner often during one -- every 250 ms in the QUI and QUI Collector.
    void status_update(const TunerSnapshot &snap);

    bool is_active() const { return active; }
    bool is_atsc3() const { return req.atsc3; }
    QString filename() const { return current_save_filename; }   // current attempt's file
    const CaptureRequest &request() const { return req; }

signals:
    void status_message(const QString &message);   // progress, for a status bar
    void countdown(int seconds_remaining);         // -1 while starting or restarting
    // Emitted once, when the capture is over for good. Nothing further
    // happens after it; the owner can deleteLater() the session.
    void finished(CaptureSession::Outcome outcome, const QString &message);
    // A problem worth a dialog box, emitted right after finished().
    void alert(const QString &message, bool critical);

private slots:
    void handle_atsc3_readyRead();
    void handle_atsc3_save_finished();
    void check_atsc3_status();
    void update_atsc3_countdown();
    void handle_atsc1_worker_finished(bool success, QString msg);
    void handle_atsc1_worker_error(QString filename, QString reason);

private:
    void start_atsc3_save();
    void start_atsc1_save();
    void perform_auto_restart();
    bool out_of_attempts();       // max_attempts reached: ends the capture
    void teardown_atsc3_transfer();
    void cleanup_atsc1_worker();
    // Ends the capture: stops everything, frees and retunes the tuner, then
    // emits finished (an empty message = the usual "Save stopped/finished.").
    void finish(Outcome outcome, const QString &message,
                const QString &alert_text = QString(), bool alert_critical = false);
    void restore_tuner_state();
    QString release_tuner_from_http();
    long get_stream_id_value(bool is_atsc3);
    QString read_plpinfo();
    QString read_streaminfo();
    void start_worker(QObject *worker, bool atsc3_errors_restart);
    QString l1_sidecar_filename() const;
    void write_l1_sidecar();
    void remove_capture_files();

    CaptureRequest req;
    struct hdhomerun_device_t *dev = nullptr;   // control connection, this thread only

    bool active = false;
    int save_attempts = 0;
    int plp_lock_checks = 0;      // 3.0: checks so far waiting for PLPs to lock
    QString current_save_filename;
    QTimer *restart_timer;

    // ATSC 3.0
    QNetworkAccessManager *nam;
    QNetworkReply *current_reply = nullptr;
    QFile *save_file = nullptr;
    QTimer *atsc3_monitor_timer;
    QTimer *countdown_timer;
    qint64 countdown_end_ms = 0;
    qint64 atsc3_save_started_ms = 0;
    bool atsc3_seen_good = false;
    TunerSnapshot last_snapshot;
    QString cached_plp_str;
    QString cached_format;
    bool cached_is_pcap = false;
    int cached_duration = 30;

    // ATSC 1.0 (HDHomeRun), and both standards on a USB tuner
    QThread *worker_thread = nullptr;
    SaveWorker *save_worker = nullptr;
    UsbCaptureWorker *usb_worker = nullptr;
};

#endif // CAPTURE_SESSION_H
