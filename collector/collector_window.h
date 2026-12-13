/*
 * collector_window.h
 *
 * QUI Collector's window: pick a tuner, select channels, and capture each
 * one in turn (ATSC 1.0 transport stream, ATSC 3.0 ALP/IPv4 PCAP or .dbg)
 * with the QUI's restart on error. Built on hdhr_core.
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

#ifndef COLLECTOR_WINDOW_H
#define COLLECTOR_WINDOW_H

#include "hdhr_common.h"
#include "status_poller.h"
#include "discovery.h"
#include "capture_session.h"
#include "collector_settings.h"
#include "tsid_calls.h"

#include <QMainWindow>
#include <QList>
#include <QStyledItemDelegate>
#include <QVector>
#include <QSet>
#include <QHash>

class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QThread;
class QTimer;
class QToolButton;

// Paints the rows: selected ones in a clear blue, and the active one (being
// captured or metered) in its own colour, which differs when it's also
// selected. The signal-strength colours of the cells always show.
class ActiveRowDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    int active_row = -1;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

class CollectorWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit CollectorWindow(QWidget *parent = nullptr);
    ~CollectorWindow();

protected:
    void showEvent(QShowEvent *event) override;

private slots:
    void refresh_tuners();
    void tuner_chosen(int index);
    void open_settings();
    void start_scan();
    void stop_scan();
    void handle_snapshot(TunerSnapshot snap);
    void handle_capture_finished(CaptureSession::Outcome outcome, const QString &message);

private:
    // One entry in the tuner drop-down
    struct TunerEntry {
        QString label;          // "10AE4A52-0 (192.168.50.77)", "GTMedia-0", "DVB-1"
        QString name;           // "10AE4A52-0", "GTMedia-0", "DVB-1"
        QString ip;             // HDHomeRun address
        int tuner = 0;          // HDHomeRun tuner index, or USB adapter number
        bool usb = false;
        int usb_kind = 0;       // tuner_kind (tuner.h) of a USB tuner
    };

    // Column numbers of the channel tables (AtscInfo's, without its report button)
    enum { COL_CHANNEL, COL_STATUS, COL_STRENGTH, COL_QUALITY, COL_TSID, COL_CALL, COL_PROGRAMS, NUM_COLS };

    // Where the scan of the current channel is
    enum ScanState { IDLE, WAIT_LOCK, WAIT_PLPS, CAPTURING, WAIT_INFO };

    void build_ui();
    QTableWidget *make_table();
    void rebuild_channel_tables();          // from settings.channels
    void fit_window_to_tables();            // taller, so the channels show without scrolling
    QTableWidget *table_for(int channel, int *row) const;
    void set_cell(int channel, int column, const QString &text, const QColor &background = QColor());
    void set_status_cell(int channel, const QString &text, const QString &tooltip = QString(),
                         const QColor &background = QColor());
    void select_channel(int channel, bool selected);
    QVector<int> selected_channels() const;
    void set_active_channel(int channel);   // highlighted row; 0 = none
    void show_status(const QString &text, int remaining = -1);   // remaining: capture countdown (s)
    void show_signal_cells(int channel, int strength, int quality, const QString &raw = QString());
    static QList<int> locked_plps(const QString &plpinfo);
    void update_scan_button();
    void set_meters(bool locked, int strength, int quality, int symbol, const QString &raw = QString());
    static void color_meter(QProgressBar *bar, const QString &color);
    void channel_clicked(QTableWidget *table, int row);
    void step_metering(int kind);
    void toggle_metered_selection();
    // Right-click: tune a channel as ATSC 1.0 or 3.0 instead of searching
    // for either ("auto"). Not saved: the stations change with the place.
    enum Standard { STD_AUTO, STD_ATSC1, STD_ATSC3 };
    QHash<int, int> forced_standard;
    QString spec_for(int channel) const;
    void show_standard(int channel);
    void channel_menu(QTableWidget *table, const QPoint &pos);
    void stop_pressed();
    void stop_metering();
    void update_stop_button();
    void start_pat_scan();
    void show_stream_info(int channel, const QString &streaminfo, bool atsc3 = false);
    void load_tsid_calls();
    void check_info(const TunerSnapshot &snap);
    void meter_channel(int channel);

    // The chosen tuner
    const TunerEntry *current_tuner() const;
    void tune(const QString &spec);
    void close_control();

    // The scan
    void next_channel();
    void begin_capture(const TunerSnapshot &snap);
    void start_plp_check();                 // watch the PLPs lock, before capturing
    void check_plps(const TunerSnapshot &snap);
    void plps_wont_lock(const QString &why);
    void start_session();
    void channel_done(const QString &status, const QString &tooltip = QString(),
                      const QColor &background = QColor());
    void finish_scan(const QString &message);
    void set_scan_ui(bool running);

    CollectorSettings settings;
    QVector<int> channels;                  // as listed, in order
    QList<TunerEntry> tuners;
    int current_index = -1;                 // in tuners
    QString channel_map_name = "us-bcast";  // the tuner's, for file names

    // Scan state
    bool scanning = false;
    static const QColor problem_pink;
    static const QColor atsc3_green, atsc1_lavender;
    bool pat_scan = false;                  // this scan reads stream info instead of capturing
    QSet<int> pat_done;                     // ... and these channels are done
    qint64 info_started_ms = 0;             // PAT scan: when it locked
    qint64 info_stable_since_ms = 0;        // ... and since the stream info last changed
    QString last_info;
    TsidCalls tsid_calls;                   // Call column, by TSID
    QString shown_tuner;                    // the tuner the channel results are for
    ScanState state = IDLE;
    int scan_channel = 0;                   // being captured
    bool scan_atsc3 = false;                // what it locked as
    QString scan_spec;                      // channel string it's tuned to ("auto:33", "atsc3:34:0+1")
    QString last_raw_status;                // latest status line (dBm or not)
    qint64 tuned_at_ms = 0;
    int ready_count = 0;                    // readings in a row with a lock
    qint64 plp_check_started_ms = 0;
    qint64 stable_since_ms = 0;             // all asked-for PLPs locked since (0: not now)
    int flaps = 0;                          // times they were all locked, then not
    QList<int> plps;                        // ATSC 3.0 PLPs asked for (empty: the tuner's choice)
    QList<int> all_plps;                    // ... and every PLP the channel has
    bool plp16_dropped = false;
    QString plp_freq;                       // frequency part of the ATSC 3.0 channel string
    int done_count = 0, saved_count = 0, nolock_count = 0, failed_count = 0;
    CaptureSession *capture = nullptr;
    int active_channel = 0;                 // highlighted row (scan or metering)
    int metering_channel = 0;               // tuned by a click when not scanning

    // Top row
    QComboBox *tuner_box;
    QToolButton *refresh_button;
    QToolButton *settings_button;
    // Scan Status
    QProgressBar *status_bar_line;          // status text; fills as a capture runs
    QString status_text;
    QLabel *channel_label;
    QProgressBar *scan_progress;
    // Meters
    QProgressBar *strength_bar;
    QProgressBar *quality_bar;
    QProgressBar *symbol_bar;
    // Channels
    QTableWidget *left_table;
    QTableWidget *right_table;
    ActiveRowDelegate *left_delegate;
    ActiveRowDelegate *right_delegate;
    // Bottom row
    QPushButton *select_all_button;
    QPushButton *select_none_button;
    QPushButton *scan_button;
    QPushButton *pat_button;
    QPushButton *stop_button;

    // Status of the chosen tuner, read on its own thread (which also holds a
    // USB tuner); HDHomeRuns are tuned through our own control connection
    QThread *poller_thread;
    StatusPoller *poller;
    QTimer *poll_timer;
    int device_generation = 0;
    int tune_generation = 0;
    int poll_tune_generation = 0;
    bool poll_in_flight = false;
    struct hdhomerun_device_t *control = nullptr;

    QThread *discover_thread = nullptr;
};

#endif // COLLECTOR_WINDOW_H
