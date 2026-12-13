/*
 * mainwindow.h
 *
 * Main window declarations. The parts shared with other tools (status
 * polling, channel maps, discovery, captures) are in core/.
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

#ifndef MAINWINDOW_H
#define MAINWINDOW_H

// hdhr_core: libhdhomerun (with the Windows networking headers it needs --
// keep this first), the status poller, channel maps, discovery and captures
#include "hdhr_common.h"
#include "status_poller.h"
#include "channel_map.h"
#include "discovery.h"
#include "capture_session.h"

#include <QMainWindow>
#include <QHash>
#include <QListWidgetItem>
#include <QTimer>
#include <QList>
#include <QProcess>
#include <QThread>
#include <QCloseEvent>
#include <functional>

QT_BEGIN_NAMESPACE
namespace Ui { class MainWindow; }
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void on_ScanButton_clicked();
    void on_DeviceList_itemClicked(QListWidgetItem *item);
    void on_BroadcastMapBox_currentTextChanged(const QString &arg1);
    void on_ChannelWheel_valueChanged(int arg1);

    void on_SeekUpButton_clicked();
    void on_SeekDownButton_clicked();

    void on_ViewButton_clicked();
    void on_StopButton_clicked();
    void handle_vlc_finished(int exitCode, QProcess::ExitStatus exitStatus);

    void on_ProgramBox_activated(int index);
    void on_PLPList_itemChanged(QListWidgetItem *item);

    void on_IPButton_clicked();

    // Copy Buttons
    void on_PLPCopyButton_clicked();
    void on_L1CopyButton_clicked();

    // L1 Info Button
    void on_L1InfoButton_clicked();

    // Save Feature Slots
    void on_SaveButton_clicked();
    void on_SetFolderButton_clicked();
    void handle_capture_finished(CaptureSession::Outcome outcome, const QString &message);

    void request_status_poll();                       // status_timer tick
    void handle_status_snapshot(TunerSnapshot snap);  // poller result

private:
    Ui::MainWindow *ui;
    QTimer *status_timer;
    QProcess *vlc_process;        // created per View; nullptr when not viewing
    int view_generation = 0;      // invalidates delayed View steps after Stop

    // Status polling thread
    QThread *poller_thread;
    StatusPoller *poller;
    int device_generation = 0;   // bumped when the tuner/device changes
    int tune_generation = 0;     // bumped on every retune from the GUI
    int poll_tune_generation = 0;
    bool poll_in_flight = false;
    QString current_l1_string;   // latest raw L1 string, for Copy L1 String

    struct hdhomerun_device_t* active_device;
    QString current_device_id;
    QString current_device_ip;
    int current_tuner_index;

    // USB tuner (cxd28xx driver on Linux, e.g. the HDTV Mate) when >= 0: its
    // /dev/dvb adapter number. The status poller's thread has it open (see
    // StatusPoller); active_device is null then. As in the TUI, these have
    // no program list, View or channel maps, and capture ALP pcap for 3.0.
    int current_usb_adapter = -1;
    int current_usb_kind = 0;                  // its tuner_kind (tuner.h)
    bool is_usb() const { return current_usb_adapter >= 0; }
    bool tuner_selected() const { return active_device || is_usb(); }
    void tune_channel(const QString &spec);   // either kind of tuner
    bool read_status_now(struct hdhomerun_tuner_status_t *status, QByteArray *raw);   // short wait
    void add_usb_tuner(const FoundDevice &d);
    void handle_usb_opened(bool ok, bool read_only);

    QString last_plp_freq;

    // Seek State
    bool is_seeking;
    bool seek_cancel_requested;

    // Save State: the capture itself (file names, restarts, ...) is a
    // CaptureSession from core/; this window just starts it and shows it.
    CaptureSession *capture = nullptr;
    bool is_saving;                  // capture != nullptr
    qint64 plp_user_change_ms = 0;   // when a PLP tick box was last changed by hand
    QString save_directory;
    void start_capture(const CaptureRequest &request);
    void stop_current_save_operation();
    void show_save_remaining(int seconds);   // -1: no countdown yet

    // Helpers
    void create_persistent_connection();
    void destroy_persistent_connection();

    struct hdhomerun_device_t* get_device_handle();
    QString device_connect_string() const;   // device IP, falls back to device ID

    // Channel map, from libhdhomerun's own tables, sorted by channel number.
    // Drives the channel spinner, seek, and frequency -> channel conversion.
    ChannelMap channel_map;
    int wheel_last_value = 0;             // last value the spinner settled on
    // The Standard drop-down: channels to tune as ATSC 1.0 or 3.0 instead of
    // "auto", for this run only (not saved: the stations change with the
    // place). Cleared when the channel map changes.
    enum Standard { STD_AUTO, STD_ATSC1, STD_ATSC3 };
    QHash<int, int> forced_standard;
    QString forced_map;                   // the channel map they're for
    QString spec_for(int channel) const;
    void show_standard(int channel);
    void set_standard(int standard);
    void rebuild_channel_list(const QString &channelmap);
    void populate_channel_maps();   // maps the device supports, from /sys/features
    int next_valid_channel(int from, int direction, bool wrap) const { return channel_map.next_channel(from, direction, wrap); }
    int frequency_to_channel(long freq) const { return channel_map.frequency_to_channel(freq); }
    void set_wheel_silently(int value);

    // Device list items: UserRole = IP, +1 = tuner, +2 = device ID,
    // +3 = remembered (added by IP), +4 = found by Scan's broadcast discovery
    void add_device_tuners(const QString &ip, const QString &device_id, int tuner_count,
                           bool remembered = false, bool discovered = true);
    void add_unreachable_device(const QString &ip);   // greyed "not found" entry
    void select_first_tuner();                        // first enabled entry, if any

    // Addresses added with Enter IP, kept between runs and re-added after
    // every scan. Right-click one in the device list to forget it.
    QStringList remembered_ips() const { return load_remembered_ips(); }
    void set_remembered_ips(const QStringList &ips) { save_remembered_ips(ips); }
    void remember_ip(const QString &ip);
    void forget_remembered_ip(const QString &ip);
    void show_device_menu(const QPoint &pos);

    // Background device discovery (Scan, Enter IP), so the window never freezes
    QThread *scan_thread = nullptr;
    bool is_scanning = false;
    void run_scan_in_background(std::function<QList<FoundDevice>()> job, const QString &busy_msg,
                                std::function<void(const QList<FoundDevice> &)> done);
    void forget_current_device(bool clear_list = true);   // drop connections (+ the device list)
    bool ui_busy() const { return is_saving || is_seeking || is_scanning; }

    void update_programs_list(const QString &streaminfo);
    void update_plp_ui(const TunerSnapshot &snap);
    void update_stream_ids(const TunerSnapshot &snap, bool is_atsc3);
    void clear_tuned_channel_info();   // blank programs/IDs/PLPs on retune
    void point_poller_at_current_device();   // (re)targets the poller thread
    void stop_view();                        // stop VLC + clear tuner target, non-blocking

    void colorize_bar(class QProgressBar* bar, int value, long db_val, QString unit);
    void perform_seek(int direction);

    void set_ui_enabled(bool enabled);

    // VLC: on PATH, in its usual install folder, or wherever you pointed us last time
    QString find_vlc();
};
#endif // MAINWINDOW_H
