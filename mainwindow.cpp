/*
 * mainwindow.cpp
 *
 * Main window: device list, tuning, signal status, PLP selection, viewing
 * in VLC, and starting/showing captures. Discovery, status polling, channel
 * maps and the captures themselves are in core/ (hdhr_core).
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

#include "mainwindow.h"
#include "ui_mainwindow.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDebug>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QInputDialog>
#include <QIntValidator>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QShortcut>
#include <QStandardPaths>
#include <QStyle>
#include <QTextEdit>
#include <QTextStream>
#include <QVBoxLayout>
#include <cstring>
#include <functional>
#include <memory>

// The shared TUI/RENDER L1 files, for the L1 Info window, and the TUI's
// tuner layer, for USB tuners
extern "C" {
#include "l1_details.h"
#include "tuner.h"
}

// Define specific constant if not in header
#ifndef MAX_DISPLAY_LINES
#define MAX_DISPLAY_LINES 1024
#endif

// Text colours, as in the TUI: green = locked, red = not locked / encrypted.
// Mid-tones, so they read on both light and dark themes.
static const QColor kGoodColor(46, 160, 67);
static const QColor kBadColor(209, 52, 56);

// =========================================================
// MAIN WINDOW
// =========================================================

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);

    // Version comes from CMakeLists.txt (project VERSION), via main.cpp
    this->setWindowTitle(QString("HDHomeRun Config QUI v%1").arg(QApplication::applicationVersion()));
    // (the window icon is the application's, set in main.cpp)

    active_device = nullptr;
    last_plp_freq = "";
    is_saving = false;
    is_seeking = false;
    seek_cancel_requested = false;
    current_tuner_index = 0;

    vlc_process = nullptr;   // created per View in on_ViewButton_clicked()

    // Status polling runs in its own thread with its own device handle.
    qRegisterMetaType<TunerSnapshot>("TunerSnapshot");
    poller_thread = new QThread(this);
    poller = new StatusPoller;          // no parent: it moves to poller_thread
    poller->moveToThread(poller_thread);
    connect(poller, &StatusPoller::snapshot_ready, this, &MainWindow::handle_status_snapshot);
    connect(poller, &StatusPoller::usb_device_opened, this, &MainWindow::handle_usb_opened);
    poller_thread->start();

    status_timer = new QTimer(this);
    connect(status_timer, &QTimer::timeout, this, &MainWindow::request_status_poll);

    QSettings settings("HDHomeRunQUI", "Config");
    save_directory = settings.value("save_directory", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).toString();
    if (save_directory.isEmpty()) {
        save_directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    }

    // These widgets are shown/hidden as the signal changes (ATSC 1.0 vs 3.0).
    // Keep their space reserved so the layout doesn't jump around.
    for (QWidget *w : std::initializer_list<QWidget*>{ui->L1CopyButton,
                                                      ui->L1InfoButton, ui->PLPCopyButton,
                                                      ui->A3SaveTypeBox, ui->A3SaveTypeLabel}) {
        if (!w) continue;
        QSizePolicy sp = w->sizePolicy();
        sp.setRetainSizeWhenHidden(true);
        w->setSizePolicy(sp);
    }

    // Seek buttons: the desktop theme's media icons (Breeze has them), falling
    // back to Qt's built-in ones -- much easier to see than the unicode arrows.
    ui->SeekDownButton->setText(QString());
    ui->SeekDownButton->setIcon(QIcon::fromTheme("media-seek-backward",
                                                 style()->standardIcon(QStyle::SP_MediaSeekBackward)));
    ui->SeekDownButton->setToolTip("Seek down to the previous channel with a signal (Ctrl+Left)");
    ui->SeekUpButton->setText(QString());
    ui->SeekUpButton->setIcon(QIcon::fromTheme("media-seek-forward",
                                               style()->standardIcon(QStyle::SP_MediaSeekForward)));
    ui->SeekUpButton->setToolTip("Seek up to the next channel with a signal (Ctrl+Right)");
    for (QPushButton *b : {ui->SeekDownButton, ui->SeekUpButton}) b->setIconSize(QSize(20, 20));

    // 0 shows as blank ("nothing selected"); the maximum comes from the channel map
    ui->ChannelWheel->setMinimum(0);
    ui->ChannelWheel->setSpecialValueText(" ");
    // Typing a channel tunes when it's finished (Enter, or leaving the field),
    // not at each digit: otherwise the "1" of "12" tunes, and since 1 isn't a
    // channel it jumps to 2. The arrows and the mouse wheel still tune at once.
    ui->ChannelWheel->setKeyboardTracking(false);

    ui->BroadcastMapBox->addItems({"us-bcast", "us-cable", "us-hrc", "us-irc"});
    rebuild_channel_list(ui->BroadcastMapBox->currentText());

    ui->StandardBox->setToolTip("How this channel is tuned: Auto finds ATSC 1.0 or 3.0 (Ctrl+0),\n"
                                "or tune it as ATSC 1.0 (Ctrl+1) or ATSC 3.0 (Ctrl+3).\n"
                                "Kept for each channel until the program closes.");
    connect(ui->StandardBox, QOverload<int>::of(&QComboBox::activated), this, [this](int index) { set_standard(index); });
    show_standard(0);

    // Channel map / channel number, and seek down / seek up, all the same
    // width: the grid splits spare space evenly between those two columns
    // (columnstretch 0,1,1,0 in the .ui), and each gets the widest one's
    // minimum so the style's natural sizes can't make them uneven.
    {
        const QList<QWidget*> same_width = { ui->BroadcastMapBox, ui->ChannelWheel,
                                             ui->SeekDownButton, ui->SeekUpButton };
        int w = 0;
        for (QWidget *x : same_width) w = qMax(w, x->sizeHint().width());
        for (QWidget *x : same_width) x->setMinimumWidth(w);
    }

    // Duration: whole seconds only, 1 s to 24 h
    ui->DurationBox->setValidator(new QIntValidator(1, 86400, ui->DurationBox));
    ui->DurationBox->setToolTip("Capture length in seconds (1 to 86400)");

    if(ui->BarStrength) ui->BarStrength->setValue(0);
    if(ui->BarSigQuality) ui->BarSigQuality->setValue(0);
    if(ui->BarSymQuality) ui->BarSymQuality->setValue(0);

    // FIX #9: on_ProgramBox_activated and on_PLPList_itemChanged are already
    // connected automatically by setupUi() (connectSlotsByName), so no manual
    // connect() here -- doing both made each slot fire twice.

    if (ui->L1CopyButton) ui->L1CopyButton->setVisible(false);
    if (ui->L1InfoButton) ui->L1InfoButton->setVisible(false);
    if (ui->PLPCopyButton) ui->PLPCopyButton->setVisible(false);

    if (ui->A3SaveTypeBox) ui->A3SaveTypeBox->setVisible(false);
    if (ui->A3SaveTypeLabel) ui->A3SaveTypeLabel->setVisible(false);

    // SLT BSID half of the ID row only appears on ATSC 3.0
    if (ui->LabelSLTBSID) ui->LabelSLTBSID->setVisible(false);
    if (ui->SLTBSIDBox) ui->SLTBSIDBox->setVisible(false);
    ui->TSIDBox->setText("Not Set");

    // FIX #5: QShortcut fires even when the matching button is disabled, so
    // every shortcut except Stop is ignored while a save or seek is running.
    auto add_shortcut = [this](const QKeySequence &seq, std::function<void()> fn) {
        QShortcut *sc = new QShortcut(seq, this);
        connect(sc, &QShortcut::activated, this, [this, fn]() {
            if (ui_busy()) return;
            fn();
        });
    };
    add_shortcut(QKeySequence(Qt::Key_S), [this](){ on_ScanButton_clicked(); });
    add_shortcut(QKeySequence(Qt::Key_V), [this](){ on_ViewButton_clicked(); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_Right), [this](){ on_SeekUpButton_clicked(); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_Left),  [this](){ on_SeekDownButton_clicked(); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_Up),    [this](){ ui->ChannelWheel->stepUp(); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_Down),  [this](){ ui->ChannelWheel->stepDown(); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_0),     [this](){ set_standard(STD_AUTO); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_1),     [this](){ set_standard(STD_ATSC1); });
    add_shortcut(QKeySequence(Qt::CTRL | Qt::Key_3),     [this](){ set_standard(STD_ATSC3); });

    // Stop stays live while busy: it stops a save or cancels a seek.
    QShortcut *stopKey = new QShortcut(QKeySequence(Qt::Key_Space), this);
    connect(stopKey, &QShortcut::activated, this, [this](){ on_StopButton_clicked(); });

    // Right-click a remembered address in the device list to forget it
    ui->DeviceList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->DeviceList, &QWidget::customContextMenuRequested, this, &MainWindow::show_device_menu);

    // First scan once the event loop is running, so the window appears first
    QTimer::singleShot(0, this, &MainWindow::on_ScanButton_clicked);
}

MainWindow::~MainWindow()
{
    // A scan still running must finish before we go (the window is already
    // hidden by now, so this wait isn't visible).
    if (scan_thread) {
        scan_thread->disconnect(this);
        scan_thread->wait();
        delete scan_thread;
        scan_thread = nullptr;
        if (is_scanning) QApplication::restoreOverrideCursor();
    }

    status_timer->stop();
    if (capture) {
        // Its destructor stops the capture and tunes back, without signals
        capture->disconnect(this);
        delete capture;
        capture = nullptr;
        is_saving = false;
    }
    stop_view();   // also clears the tuner target so the device stops streaming

    poller_thread->quit();
    poller_thread->wait();
    delete poller;
    poller = nullptr;

    destroy_persistent_connection();
    delete ui;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // Let a running seek loop unwind promptly instead of finishing the band.
    seek_cancel_requested = true;
    QMainWindow::closeEvent(event);
}

// ... [Helper functions] ...

// FIX #10: connect by IP whenever we know it. Connecting by device ID needs
// broadcast discovery, which fails for devices only reachable by IP (routed
// subnet, second NIC, etc.). Returns just the IP (or ID as a fallback);
// callers set the tuner with hdhomerun_device_set_tuner() afterwards.
QString MainWindow::device_connect_string() const {
    return !current_device_ip.isEmpty() ? current_device_ip : current_device_id;
}

void MainWindow::create_persistent_connection() {
    if (active_device) return;
    QString dev_str = device_connect_string();
    if (dev_str.isEmpty()) return;
    active_device = hdhomerun_device_create_from_str(dev_str.toUtf8().constData(), NULL);
    if (active_device) {
        hdhomerun_device_get_name(active_device);
        hdhomerun_device_set_tuner(active_device, current_tuner_index);
        qDebug() << "Connected to" << QString("%1-%2").arg(current_device_id).arg(current_tuner_index)
                 << "at" << dev_str;
    }
}
void MainWindow::destroy_persistent_connection() {
    if (active_device) {
        hdhomerun_device_destroy(active_device);
        active_device = nullptr;
    }
}
struct hdhomerun_device_t* MainWindow::get_device_handle() { return active_device; }
// Loads a channel map (us-bcast, us-cable, ...) and fits the spinner to it.
void MainWindow::rebuild_channel_list(const QString &channelmap) {
    channel_map.load(channelmap);
    if (channelmap != forced_map) {       // other numbers, other frequencies
        forced_standard.clear();
        forced_map = channelmap;
    }

    // Read the value first: setting a lower maximum clamps it (e.g. cable 120
    // would become broadcast 36), and the clamp must not retune the tuner.
    int v = ui->ChannelWheel->value();
    ui->ChannelWheel->blockSignals(true);
    ui->ChannelWheel->setMaximum(channel_map.isEmpty() ? 0 : channel_map.numbers().last());
    ui->ChannelWheel->blockSignals(false);

    // Keep the channel if it exists in the new map, otherwise show blank
    set_wheel_silently(channel_map.contains(v) ? v : 0);
}

// Moves the spinner without retuning.
void MainWindow::set_wheel_silently(int value) {
    ui->ChannelWheel->blockSignals(true);
    ui->ChannelWheel->setValue(value);
    ui->ChannelWheel->blockSignals(false);
    wheel_last_value = value;
    show_standard(value);
}

void MainWindow::colorize_bar(QProgressBar* bar, int value, long db_val, QString unit) {
    QString color;
    if (value >= 75) color = "#4CAF50";
    else if (value >= 50) color = "#FFEB3B";
    else color = "#F44336";
    QString text_format;
    if (db_val != -999) text_format = QString("%p% (%1 %2)").arg(db_val).arg(unit);
    else text_format = "%p%";
    bar->setFormat(text_format);
    bar->setStyleSheet(QString("QProgressBar { text-align: center; font-weight: bold; color: black; border: 1px solid gray; border-radius: 3px; } QProgressBar::chunk { background-color: %1; width: 1px; }").arg(color));
}

// =========================================================
// SAVE FEATURE IMPLEMENTATION
// =========================================================

void MainWindow::on_SaveButton_clicked()
{
    if (is_saving) {
        stop_current_save_operation();
        return;
    }

    if (!tuner_selected()) return;

    bool duration_ok = false;
    int duration = ui->DurationBox->text().toInt(&duration_ok);
    if (!duration_ok || duration < 1 || duration > 86400) {
        QMessageBox::warning(this, "Save", "Enter a duration in seconds, from 1 to 86400.");
        ui->DurationBox->setFocus();
        ui->DurationBox->selectAll();
        return;
    }

    // A running VLC view and a save can't share the tuner target.
    stop_view();

    struct hdhomerun_tuner_status_t status;
    QByteArray raw;
    if (!read_status_now(&status, &raw)) {
        ui->statusbar->showMessage("Error reading status.");
        return;
    }

    CaptureRequest req;
    req.device_ip = current_device_ip;
    req.device_id = current_device_id;
    req.tuner = current_tuner_index;
    req.save_directory = save_directory;
    req.duration_sec = duration;
    req.restart_on_error = ui->RestartCheckbox->isChecked();
    // TUI logic: the channel string exactly as it is now, so restarts and the
    // end of the capture put the tuner back in this state (PLPs included).
    req.original_channel = QString::fromUtf8(status.channel);
    req.atsc3 = QString(status.lock_str).contains("atsc3");
    req.channel_map = channel_map;
    if (is_usb()) {
        req.device_ip.clear();
        req.usb_adapter = current_usb_adapter;
        req.usb_kind = current_usb_kind;
        req.usb_host = poller;
    }

    if (req.atsc3) {
        if (is_usb()) {
            req.atsc3_format = "alp-pcap";   // all a USB tuner captures for 3.0
        } else if (ui->A3SaveTypeBox->isVisible()) {
            // PCAP formats are offered on models that report dBm
            QString txt = ui->A3SaveTypeBox->currentText();
            if (txt == "ALP PCAP") req.atsc3_format = "alp-pcap";
            else if (txt == "IPv4 PCAP") req.atsc3_format = "ipv4-pcap";
        }
        // The ticked PLPs; none ticked = whatever is locked when it starts
        for (int i = 0; i < ui->PLPList->count(); ++i) {
            QListWidgetItem *it = ui->PLPList->item(i);
            if (it->checkState() == Qt::Checked) req.plps.append(it->data(Qt::UserRole).toInt());
        }
    }

    start_capture(req);
}

void MainWindow::start_capture(const CaptureRequest &request)
{
    set_ui_enabled(false);
    is_saving = true;
    ui->SaveButton->setText("Stop");

    // An ATSC 3.0 capture judges every status reading for drops: read more often
    if (request.atsc3 && !request.is_usb()) status_timer->setInterval(250);

    capture = new CaptureSession(request, this);
    connect(capture, &CaptureSession::status_message, this, [this](const QString &msg) {
        ui->statusbar->showMessage(msg);
    });
    connect(capture, &CaptureSession::countdown, this, &MainWindow::show_save_remaining);
    connect(capture, &CaptureSession::finished, this, &MainWindow::handle_capture_finished);
    connect(capture, &CaptureSession::alert, this, [this](const QString &text, bool critical) {
        // After the current call unwinds, so the dialog's event loop never
        // runs inside the capture's own code
        QTimer::singleShot(0, this, [this, text, critical]() {
            if (critical) QMessageBox::critical(this, "Save", text);
            else QMessageBox::warning(this, "Save", text);
        });
    });
    capture->start();
}

void MainWindow::stop_current_save_operation()
{
    if (capture) capture->stop();   // reports back through handle_capture_finished
}

void MainWindow::handle_capture_finished(CaptureSession::Outcome outcome, const QString &message)
{
    Q_UNUSED(outcome);
    if (capture) capture->deleteLater();
    capture = nullptr;
    is_saving = false;
    if (status_timer->isActive()) status_timer->setInterval(500);
    set_ui_enabled(true);
    ui->SaveButton->setText("Save");
    ui->statusbar->showMessage(message);
}

// Button shows "Stop (0:27)", status bar names the file. -1: just "Stop".
void MainWindow::show_save_remaining(int seconds)
{
    if (seconds < 0 || !capture) {
        ui->SaveButton->setText("Stop");
        return;
    }
    QString t = QString("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
    ui->SaveButton->setText(QString("Stop (%1)").arg(t));
    QString name = QFileInfo(capture->filename()).fileName();
    QString kind = capture->is_atsc3() ? "3.0" : "1.0";
    if (seconds > 0) {
        ui->statusbar->showMessage(QString("Saving ATSC %1 - %2 remaining - %3").arg(kind).arg(t).arg(name));
    } else {
        ui->statusbar->showMessage(QString("Saving ATSC %1 - finishing - %2").arg(kind).arg(name));
    }
}

void MainWindow::on_SetFolderButton_clicked()
{
    QString dir = QFileDialog::getExistingDirectory(this, tr("Select Save Directory"),
                                                    save_directory,
                                                    QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (!dir.isEmpty()) {
        save_directory = dir;
        QSettings settings("HDHomeRunQUI", "Config");
        settings.setValue("save_directory", save_directory);
        ui->statusbar->showMessage("Save location set to: " + save_directory);
    }
}

void MainWindow::set_ui_enabled(bool enabled) {
    ui->ScanButton->setEnabled(enabled);
    ui->DeviceList->setEnabled(enabled);
    ui->ChannelWheel->setEnabled(enabled);
    ui->StandardBox->setEnabled(enabled && ui->ChannelWheel->value() > 0);
    ui->ViewButton->setEnabled(enabled);
    ui->SeekUpButton->setEnabled(enabled);
    ui->SeekDownButton->setEnabled(enabled);
    ui->ProgramBox->setEnabled(enabled);
    ui->BroadcastMapBox->setEnabled(enabled);
    ui->IPButton->setEnabled(enabled);
    if(ui->SetFolderButton) ui->SetFolderButton->setEnabled(enabled);
    // Changing PLPs or save options mid-capture would retune under the save
    if(ui->PLPList) ui->PLPList->setEnabled(enabled);
    if(ui->DurationBox) ui->DurationBox->setEnabled(enabled);
    if(ui->RestartCheckbox) ui->RestartCheckbox->setEnabled(enabled);
    if(ui->A3SaveTypeBox) ui->A3SaveTypeBox->setEnabled(enabled && !is_usb());   // USB: ALP pcap only
}

// =========================================================
// SCANNING & SELECTION
// =========================================================
// Drops the current tuner (VLC view, connections, status thread) and empties
// the device list, ready for a fresh list.
void MainWindow::forget_current_device(bool clear_list)
{
    on_StopButton_clicked();   // stops VLC and clears the tuner target
    status_timer->stop();
    destroy_persistent_connection();
    // Tell the status thread to drop its handle too
    device_generation++;
    {
        int gen = device_generation;
        StatusPoller *p = poller;
        QMetaObject::invokeMethod(poller, [p, gen]() { p->set_device(QString(), 0, gen); }, Qt::QueuedConnection);
    }
    current_usb_adapter = -1;
    if (clear_list) ui->DeviceList->clear();
    clear_tuned_channel_info();
}

// Runs a discovery job on a background thread with the controls greyed out,
// then calls done() back on the GUI thread with what it found.
void MainWindow::run_scan_in_background(std::function<QList<FoundDevice>()> job, const QString &busy_msg,
                                        std::function<void(const QList<FoundDevice> &)> done)
{
    is_scanning = true;
    set_ui_enabled(false);
    ui->SaveButton->setEnabled(false);
    ui->statusbar->showMessage(busy_msg);
    QApplication::setOverrideCursor(Qt::BusyCursor);

    auto result = std::make_shared<QList<FoundDevice>>();
    scan_thread = QThread::create([job, result]() { *result = job(); });
    connect(scan_thread, &QThread::finished, this, [this, result, done]() {
        scan_thread->deleteLater();
        scan_thread = nullptr;
        is_scanning = false;
        QApplication::restoreOverrideCursor();
        set_ui_enabled(true);
        ui->SaveButton->setEnabled(true);
        done(*result);
    });
    scan_thread->start();
}

void MainWindow::on_ScanButton_clicked()
{
    // Scanning destroys the device handle; never do that under a save/seek/scan.
    if (ui_busy()) return;
    forget_current_device();

    QStringList ips = remembered_ips();
    run_scan_in_background([ips]() { return discover_all_devices(ips); }, "Scanning...",
                           [this](const QList<FoundDevice> &found) {
        int tuners = 0, missing = 0;
        for (const FoundDevice &d : found) {
            if (d.usb_adapter >= 0) {
                add_usb_tuner(d);
                tuners++;
            } else if (d.tuner_count > 0) {
                add_device_tuners(d.ip, d.device_id, d.tuner_count, d.remembered, d.discovered);
                tuners += d.tuner_count;
            } else {
                add_unreachable_device(d.ip);
                missing++;
            }
        }

        QString msg = tuners > 0 ? QString("Found %1 tuners.").arg(tuners) : QString("No devices found.");
        if (missing > 0) msg += QString(" %1 remembered address%2 didn't answer.").arg(missing).arg(missing > 1 ? "es" : "");
        ui->statusbar->showMessage(msg);
        select_first_tuner();
    });
}

// A USB tuner (cxd28xx). Same item roles as add_device_tuners(), with no
// address (UserRole), the adapter number as the tuner (+1), its name as the
// device ID (+2), and +5 marking it as USB.
void MainWindow::add_usb_tuner(const FoundDevice &d)
{
    QListWidgetItem *item = new QListWidgetItem(d.device_id);
    item->setData(Qt::UserRole, QString());
    item->setData(Qt::UserRole + 1, d.usb_adapter);
    item->setData(Qt::UserRole + 6, d.usb_kind);
    item->setData(Qt::UserRole + 2, d.device_id);
    item->setData(Qt::UserRole + 3, false);
    item->setData(Qt::UserRole + 4, true);
    item->setData(Qt::UserRole + 5, true);
    item->setToolTip(d.usb_title);
    ui->DeviceList->addItem(item);
}

void MainWindow::handle_usb_opened(bool ok, bool read_only)
{
    if (!is_usb()) return;
    if (!ok) {
        ui->statusbar->showMessage(QString("Couldn't open %1 (/dev/dvb/adapter%2).")
                                   .arg(current_device_id).arg(current_usb_adapter));
    } else if (read_only) {
        ui->statusbar->showMessage(QString("%1 is in use by another program: showing its status only.")
                                   .arg(current_device_id));
    }
}

// Tunes the selected tuner to a channel spec ("auto:33", "atsc3:25:0+1").
void MainWindow::tune_channel(const QString &spec)
{
    if (is_usb()) {
        QByteArray s = spec.toUtf8();
        int r = -1;
        poller->with_usb_tuner([&s, &r](struct tuner *t) { r = tuner_set_channel(t, s.constData()); });
        if (r <= 0) {
            // Usually another program (alp-capture, ...) holds the tuner
            ui->statusbar->showMessage(QString("Couldn't tune %1 to %2; is another program using it?")
                                       .arg(current_device_id, spec));
        }
    } else if (active_device) {
        hdhomerun_device_set_tuner_channel(active_device, spec.toStdString().c_str());
    }
}

// The selected tuner's status right now, as the HDHomeRun reports it (a USB
// tuner's is converted by the status poller). For Save and seek.
bool MainWindow::read_status_now(struct hdhomerun_tuner_status_t *status, QByteArray *raw)
{
    if (is_usb()) {
        TunerSnapshot snap;
        if (!poller->usb_status_now(&snap)) return false;
        *status = snap.status;
        *raw = snap.raw_status.toUtf8();
        return true;
    }
    if (!active_device) return false;
    char *raw_s = NULL;
    if (hdhomerun_device_get_tuner_status(active_device, &raw_s, status) <= 0) return false;
    *raw = QByteArray(raw_s ? raw_s : "");
    return true;
}

void MainWindow::add_device_tuners(const QString &ip, const QString &device_id, int tuner_count,
                                   bool remembered, bool discovered)
{
    for (int t = 0; t < tuner_count; t++) {
        QString label = QString("%1-%2").arg(device_id).arg(t);
        QListWidgetItem* item = new QListWidgetItem(label);
        item->setData(Qt::UserRole, ip);
        item->setData(Qt::UserRole + 1, t);
        item->setData(Qt::UserRole + 2, device_id);
        item->setData(Qt::UserRole + 3, remembered);
        item->setData(Qt::UserRole + 4, discovered);
        item->setToolTip(remembered ? QString("%1 (remembered; right-click to forget)").arg(ip) : ip);
        ui->DeviceList->addItem(item);
    }
}

// A remembered address that didn't answer: shown greyed out so it can still
// be forgotten (right-click), but can't be selected.
void MainWindow::add_unreachable_device(const QString &ip)
{
    QListWidgetItem *item = new QListWidgetItem(ip + " (not found)");
    item->setData(Qt::UserRole, ip);
    item->setData(Qt::UserRole + 3, true);
    item->setData(Qt::UserRole + 4, false);
    item->setFlags(item->flags() & ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable));
    item->setToolTip(QString("No answer from %1 at the last scan. Right-click to forget it.").arg(ip));
    ui->DeviceList->addItem(item);
}

void MainWindow::select_first_tuner()
{
    for (int i = 0; i < ui->DeviceList->count(); i++) {
        QListWidgetItem *it = ui->DeviceList->item(i);
        if (it->flags() & Qt::ItemIsEnabled) {
            ui->DeviceList->setCurrentRow(i);
            on_DeviceList_itemClicked(it);
            return;
        }
    }
}

void MainWindow::remember_ip(const QString &ip)
{
    QStringList ips = remembered_ips();
    if (!ips.contains(ip)) {
        ips.append(ip);
        set_remembered_ips(ips);
    }
}

// Forgets an address. Devices that only came from it leave the list (and if
// one was in use, it's disconnected); a device Scan also found just stops
// being marked as remembered.
void MainWindow::forget_remembered_ip(const QString &ip)
{
    QStringList ips = remembered_ips();
    ips.removeAll(ip);
    set_remembered_ips(ips);

    bool removed_current = false;
    for (int i = ui->DeviceList->count() - 1; i >= 0; i--) {
        QListWidgetItem *it = ui->DeviceList->item(i);
        if (it->data(Qt::UserRole).toString() != ip || !it->data(Qt::UserRole + 3).toBool()) continue;
        if (it->data(Qt::UserRole + 4).toBool()) {
            it->setData(Qt::UserRole + 3, false);
            it->setToolTip(ip);
            continue;
        }
        if (active_device && it->data(Qt::UserRole + 2).toString() == current_device_id) removed_current = true;
        delete ui->DeviceList->takeItem(i);
    }

    ui->statusbar->showMessage("Forgot " + ip + ".");
    if (removed_current) {
        forget_current_device(false);
        select_first_tuner();
    }
}

void MainWindow::show_device_menu(const QPoint &pos)
{
    if (ui_busy()) return;
    QListWidgetItem *item = ui->DeviceList->itemAt(pos);
    if (!item || !item->data(Qt::UserRole + 3).toBool()) return;   // only remembered addresses

    QString ip = item->data(Qt::UserRole).toString();
    QMenu menu(this);
    QAction *forget = menu.addAction(QString("Forget %1").arg(ip));
    if (menu.exec(ui->DeviceList->viewport()->mapToGlobal(pos)) == forget) {
        forget_remembered_ip(ip);
    }
}

void MainWindow::on_IPButton_clicked()
{
    if (ui_busy()) return;

    bool ok;
    QString ip = QInputDialog::getText(this, "Manual IP", "Enter HDHomeRun IP Address:", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || ip.isEmpty()) return;

    // Detect in the background. The current device stays connected until we
    // know the new one exists, so a typo doesn't cost you your tuner.
    run_scan_in_background([ip]() {
        QList<FoundDevice> found;
        FoundDevice d;
        d.ip = ip;
        if (detect_device(ip, &d.device_id, &d.tuner_count)) found.append(d);
        return found;
    }, "Connecting to " + ip + "...", [this, ip](const QList<FoundDevice> &found) {
        if (found.isEmpty()) {
            ui->statusbar->showMessage("No HDHomeRun found at " + ip);
            QMessageBox::warning(this, "Error", "Could not find an HDHomeRun at " + ip);
            return;
        }
        const FoundDevice &d = found.first();
        remember_ip(ip);   // re-added automatically after every scan

        // A greyed "not found" entry for this address can go now
        for (int i = ui->DeviceList->count() - 1; i >= 0; i--) {
            QListWidgetItem *it = ui->DeviceList->item(i);
            if (it->data(Qt::UserRole).toString() == ip && !(it->flags() & Qt::ItemIsEnabled)) {
                delete ui->DeviceList->takeItem(i);
            }
        }

        // Already listed (e.g. found by Scan)? Mark it remembered and select it.
        int first_match = -1;
        for (int i = 0; i < ui->DeviceList->count(); i++) {
            QListWidgetItem *it = ui->DeviceList->item(i);
            if (it->data(Qt::UserRole + 2).toString() == d.device_id) {
                it->setData(Qt::UserRole + 3, true);
                it->setToolTip(QString("%1 (remembered; right-click to forget)").arg(it->data(Qt::UserRole).toString()));
                if (first_match < 0) first_match = i;
            }
        }
        if (first_match >= 0) {
            ui->statusbar->showMessage(QString("Device %1 is already in the list; it'll now be remembered.").arg(d.device_id));
            ui->DeviceList->setCurrentRow(first_match);
            on_DeviceList_itemClicked(ui->DeviceList->item(first_match));
            return;
        }

        // Add its tuners below the ones already listed, and select the first
        int first_new = ui->DeviceList->count();
        add_device_tuners(d.ip, d.device_id, d.tuner_count, true, false);
        ui->statusbar->showMessage(QString("Added %1 (%2 tuners) at %3").arg(d.device_id).arg(d.tuner_count).arg(ip));
        if (ui->DeviceList->count() > first_new) {
            ui->DeviceList->setCurrentRow(first_new);
            on_DeviceList_itemClicked(ui->DeviceList->item(first_new));
        }
    });
}

void MainWindow::on_DeviceList_itemClicked(QListWidgetItem *item)
{
    on_StopButton_clicked();
    status_timer->stop();

    destroy_persistent_connection();

    current_device_ip = item->data(Qt::UserRole).toString();
    current_tuner_index = item->data(Qt::UserRole + 1).toInt();
    current_device_id = item->data(Qt::UserRole + 2).toString();
    current_usb_adapter = item->data(Qt::UserRole + 5).toBool() ? current_tuner_index : -1;
    current_usb_kind = item->data(Qt::UserRole + 6).toInt();

    if (is_usb()) {
        // Opened by the status poller's thread (point_poller_at_current_device)
        ui->statusbar->showMessage(QString("Selected: %1").arg(current_device_id));
        populate_channel_maps();   // just the US plan
        clear_tuned_channel_info();
        set_wheel_silently(0);
        if (ui->A3SaveTypeBox) {
            int alp = ui->A3SaveTypeBox->findText("ALP PCAP");
            if (alp >= 0) ui->A3SaveTypeBox->setCurrentIndex(alp);
            ui->A3SaveTypeBox->setEnabled(false);
        }
    } else {
        ui->statusbar->showMessage(QString("Selected: %1-%2").arg(current_device_id).arg(current_tuner_index));
        if (ui->A3SaveTypeBox) ui->A3SaveTypeBox->setEnabled(true);
        create_persistent_connection();
    }

    if (active_device) {
        populate_channel_maps();   // the maps this device supports
        QString full_map = read_tuner_var(active_device, current_tuner_index, "channelmap").trimmed();
        if (!full_map.isEmpty()) {
            ui->BroadcastMapBox->setCurrentText(full_map.split(" ").first());
        }

        clear_tuned_channel_info();
        set_wheel_silently(0);

        if (ui->A3SaveTypeBox) ui->A3SaveTypeBox->setCurrentIndex(1);
    }

    // Point the status thread at the new tuner and get a first reading now.
    point_poller_at_current_device();
    request_status_poll();
    status_timer->start(500);
}

// Fills the channel map box with the maps the device supports (from the
// "channelmap:" line of /sys/features), as the TUI does. Falls back to the
// four US maps if the device doesn't say.
void MainWindow::populate_channel_maps()
{
    // A USB tuner has no channel maps of its own: the US plan, as in the TUI
    QStringList maps = is_usb() ? QStringList{"us-bcast"} : ChannelMap::supported_maps(active_device);
    QString current = ui->BroadcastMapBox->currentText();
    ui->BroadcastMapBox->blockSignals(true);
    ui->BroadcastMapBox->clear();
    ui->BroadcastMapBox->addItems(maps);
    int idx = maps.indexOf(current);
    ui->BroadcastMapBox->setCurrentIndex(idx >= 0 ? idx : 0);
    ui->BroadcastMapBox->blockSignals(false);
    rebuild_channel_list(ui->BroadcastMapBox->currentText());
}

void MainWindow::on_BroadcastMapBox_currentTextChanged(const QString &arg1)
{
    rebuild_channel_list(arg1);
    if (!active_device) return;
    hdhomerun_device_set_tuner_channelmap(active_device, arg1.toStdString().c_str());
}

void MainWindow::on_ChannelWheel_valueChanged(int arg1)
{
    if (arg1 == 0) { wheel_last_value = 0; show_standard(0); return; }

    // Not a channel in this map (below the first one, or a gap like broadcast
    // 37): carry on to the next real channel in the direction it was moving.
    // At the bottom end, snap back without retuning.
    if (!channel_map.contains(arg1)) {
        int dir = (arg1 >= wheel_last_value) ? 1 : -1;
        int target = next_valid_channel(arg1, dir, false);
        if (target < 0) target = next_valid_channel(arg1, -dir, false);
        if (target < 0 || target == wheel_last_value) {
            set_wheel_silently(wheel_last_value);
            return;
        }
        ui->ChannelWheel->setValue(target);   // comes back in here with a valid channel
        return;
    }
    wheel_last_value = arg1;

    on_StopButton_clicked();

    if (!tuner_selected()) return;

    show_standard(arg1);
    tune_channel(spec_for(arg1));

    clear_tuned_channel_info();

    tune_generation++;      // discard any reading taken before this retune
    request_status_poll();
}

void MainWindow::on_ProgramBox_activated(int index) {
    if (index < 0) return;
    QString prog_num = ui->ProgramBox->itemData(index).toString();
    if (prog_num.isEmpty()) prog_num = program_number_from_line(ui->ProgramBox->itemText(index));
    if (prog_num.isEmpty()) return;

    if (!active_device) return;
    qDebug() << "Switching Program to:" << prog_num;

    // VLC doesn't follow a program change inside a running RTP stream (the
    // PAT/PMT change under it and the picture freezes). If we're viewing,
    // restart the view on the new program: on_ViewButton_clicked() stops the
    // old VLC, sets the program from ProgramBox, and opens a fresh one.
    if (vlc_process && vlc_process->state() != QProcess::NotRunning) {
        on_ViewButton_clicked();
        return;
    }
    hdhomerun_device_set_tuner_program(active_device, prog_num.toStdString().c_str());
}

void MainWindow::on_PLPList_itemChanged(QListWidgetItem *item)
{
    Q_UNUSED(item);   // we rebuild the PLP selection from the whole list
    if (!tuner_selected()) return;
    plp_user_change_ms = QDateTime::currentMSecsSinceEpoch();   // see update_plp_ui()
    if (last_plp_freq.isEmpty()) return;

    QStringList selected_plps;
    for (int i = 0; i < ui->PLPList->count(); ++i) {
        QListWidgetItem *it = ui->PLPList->item(i);
        if (it->checkState() == Qt::Checked) {
            selected_plps.append(QString::number(it->data(Qt::UserRole).toInt()));
        }
    }

    if (!selected_plps.isEmpty()) {
        QString cmd = QString("atsc3:%1:%2").arg(last_plp_freq).arg(selected_plps.join("+"));
        qDebug() << "PLP Update:" << cmd;
        tune_channel(cmd);
        tune_generation++;   // a reading from before this change would be stale
    }
}

void MainWindow::update_plp_ui(const TunerSnapshot &snap)
{
    if (!ui->PLPList) return;

    QString lock_str = QString::fromUtf8(snap.status.lock_str);
    QString channel_str = QString::fromUtf8(snap.status.channel);

    if (lock_str.contains("none")) return;

    if (!lock_str.contains("atsc3")) {
        if (!channel_str.startsWith("atsc3:")) {
            if (ui->PLPList->count() > 0) ui->PLPList->clear();
            last_plp_freq = "";
            if (ui->PLPCopyButton) ui->PLPCopyButton->setVisible(false);
        }
        return;
    }

    QStringList parts = channel_str.split(':');
    QString current_freq = (parts.size() >= 2) ? parts[1] : "";

    if (current_freq.isEmpty()) return;

    if (snap.plpinfo.isEmpty()) return;
    const QString &plp_data = snap.plpinfo;

    ui->PLPList->blockSignals(true);

    if (ui->PLPCopyButton) ui->PLPCopyButton->setVisible(true);

    bool specific_selection = (parts.size() >= 3);
    QList<int> active_plps;
    if (specific_selection) {
        QStringList plp_parts = parts[2].split('+');
        for (const QString &p : plp_parts) active_plps.append(p.toInt());
    }

    // A PLP is ticked if the tuner is decoding it (lock=1) -- e.g. one it
    // picked up for a program you chose to view -- or if the channel names it
    // (so one you just ticked stays ticked while it locks). For a few seconds
    // after you change a tick box, only your selection counts: until the
    // retune takes effect the tuner still reports the old PLPs as locked,
    // and an unticked box would briefly tick itself again.
    const bool recent_user_change =
        QDateTime::currentMSecsSinceEpoch() - plp_user_change_ms < 3000;
    auto should_check = [&](int plp_id, const QString &line) {
        bool selected = specific_selection && active_plps.contains(plp_id);
        bool locked = line.contains("lock=1");
        if (recent_user_change && specific_selection) return selected;
        return selected || locked;
    };

    if (current_freq != last_plp_freq) {
        ui->PLPList->clear();
        last_plp_freq = current_freq;

        QStringList lines = plp_data.split('\n');
        for (const QString &line : lines) {
            QString trimmed = line.trimmed();
            if (trimmed.isEmpty()) continue;

            int colon_idx = trimmed.indexOf(':');
            if (colon_idx != -1) {
                bool ok;
                int plp_id = trimmed.left(colon_idx).toInt(&ok);
                if (ok) {
                    QListWidgetItem *item = new QListWidgetItem(trimmed, ui->PLPList);
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                    item->setData(Qt::UserRole, plp_id);
                    if (trimmed.contains("lock=1")) item->setForeground(kGoodColor);
                    else if (trimmed.contains("lock=0")) item->setForeground(kBadColor);

                    item->setCheckState(should_check(plp_id, trimmed) ? Qt::Checked : Qt::Unchecked);
                }
            }
        }
    }
    else {
        QStringList lines = plp_data.split('\n');
        QMap<int, QString> line_map;
        for(const QString &line : lines) {
            int colon_idx = line.indexOf(':');
            if (colon_idx != -1) {
                int id = line.left(colon_idx).toInt();
                line_map.insert(id, line.trimmed());
            }
        }

        for (int i = 0; i < ui->PLPList->count(); ++i) {
            QListWidgetItem *item = ui->PLPList->item(i);
            int id = item->data(Qt::UserRole).toInt();

            if (line_map.contains(id)) {
                QString new_text = line_map[id];
                item->setText(new_text);
                if (new_text.contains("lock=1")) item->setForeground(kGoodColor);
                else if (new_text.contains("lock=0")) item->setForeground(kBadColor);
                else item->setData(Qt::ForegroundRole, QVariant());

                // Signals are blocked, so this only updates the display; it
                // doesn't send a new PLP selection to the tuner.
                Qt::CheckState want = should_check(id, new_text) ? Qt::Checked : Qt::Unchecked;
                if (item->checkState() != want) item->setCheckState(want);
            }
        }
    }

    ui->PLPList->blockSignals(false);
}

// Finds VLC: a location you picked before, then PATH, then (on Windows) the
// folder VLC's installer records in the registry and the usual Program Files
// folders. If none work, asks you to point to it once and remembers that.
QString MainWindow::find_vlc()
{
    QSettings settings("HDHomeRunQUI", "Config");
    QString saved = settings.value("vlc_path").toString();
    if (!saved.isEmpty() && QFileInfo(saved).isExecutable()) return saved;

    QString found = QStandardPaths::findExecutable("vlc");
#ifdef Q_OS_WIN
    if (found.isEmpty()) {
        QStringList candidates;
        // VLC's installer writes InstallDir here (64-bit and 32-bit VLC)
        for (auto format : { QSettings::Registry64Format, QSettings::Registry32Format }) {
            QSettings reg("HKEY_LOCAL_MACHINE\\SOFTWARE\\VideoLAN\\VLC", format);
            QString dir = reg.value("InstallDir").toString();
            if (!dir.isEmpty()) candidates << dir + "/vlc.exe";
        }
        for (const char *env : { "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432" }) {
            QString dir = qEnvironmentVariable(env);
            if (!dir.isEmpty()) candidates << dir + "/VideoLAN/VLC/vlc.exe";
        }
        for (const QString &c : candidates) {
            if (QFileInfo(c).isExecutable()) { found = QDir::cleanPath(c); break; }
        }
    }
#endif
    if (!found.isEmpty()) return found;

    // Not found: ask once
    QMessageBox::information(this, "View",
        "VLC wasn't found. If it's installed, please show me where; it'll be remembered.\n"
        "(VLC is free from videolan.org.)");
#ifdef Q_OS_WIN
    QString filter = "VLC (vlc.exe);;Programs (*.exe)";
#else
    QString filter = "VLC (vlc);;All files (*)";
#endif
    QString picked = QFileDialog::getOpenFileName(this, "Where is VLC?", QString(), filter);
    if (picked.isEmpty() || !QFileInfo(picked).isExecutable()) return QString();
    settings.setValue("vlc_path", picked);
    return picked;
}

void MainWindow::on_ViewButton_clicked()
{
    if (is_usb()) {
        // ATSC 3.0 video isn't MPEG-TS, and this tuner can't stream to VLC
        ui->statusbar->showMessage("Live viewing is not supported on this tuner.");
        return;
    }
    if (current_device_ip.isEmpty()) return;
    on_StopButton_clicked();

    if (!active_device) create_persistent_connection();
    if (!active_device) return;

    struct hdhomerun_tuner_status_t status;
    char *raw_s;
    if (hdhomerun_device_get_tuner_status(active_device, &raw_s, &status) <= 0 || QString(status.lock_str) == "none") {
        ui->statusbar->showMessage("Cannot View: No Signal Lock.");
        return;
    }

    QString prog_num = ui->ProgramBox->currentData().toString();
    if (prog_num.isEmpty() && ui->ProgramBox->count() == 0) {
        // No list yet: use the first program the tuner reports
        QString info_str = read_tuner_var(active_device, current_tuner_index, "streaminfo");
        for (const QString &line : info_str.split('\n')) {
            prog_num = program_number_from_line(line);
            if (!prog_num.isEmpty()) break;
        }
    }

    if (!prog_num.isEmpty()) {
        hdhomerun_device_set_tuner_program(active_device, prog_num.toStdString().c_str());
    } else {
        ui->statusbar->showMessage("Error: No programs found.");
        return;
    }

    QString local_ip = local_ip_toward(current_device_ip);
    int port = free_udp_port();
    if (local_ip.isEmpty() || port < 0) {
        ui->statusbar->showMessage("Network Error.");
        return;
    }

    QString vlc_path = find_vlc();
    if (vlc_path.isEmpty()) {
        ui->statusbar->showMessage("VLC not found; View needs VLC.");
        return;
    }

    QString vlc_url = QString("rtp://@:%1").arg(port);
    QStringList args;
    args << "--network-caching=1000";
    args << vlc_url;

    // 1. Start VLC. A fresh QProcess per view, so we never have to block
    //    waiting for the previous one to exit.
    vlc_process = new QProcess(this);
    // QOverload: Qt 5 has two finished() signals; this names the one Qt 6 also has
    connect(vlc_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &MainWindow::handle_vlc_finished);
    connect(vlc_process, &QProcess::errorOccurred, this, [this, vlc_path](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            stop_view();
            // Forget a saved location that no longer works, so View asks again
            QSettings settings("HDHomeRunQUI", "Config");
            if (settings.value("vlc_path").toString() == vlc_path) settings.remove("vlc_path");
            ui->statusbar->showMessage("Could not start VLC at " + QDir::toNativeSeparators(vlc_path) + ".");
        }
    });
    vlc_process->start(vlc_path, args);
    ui->statusbar->showMessage("Starting VLC...");

    // 2./3. Give VLC 750 ms to open its socket, then set target and program --
    //       via a timer instead of sleeping on the GUI thread. If Stop was
    //       pressed meanwhile, view_generation has changed and we do nothing.
    int gen = view_generation;
    QString target = QString("rtp://%1:%2").arg(local_ip).arg(port);
    QTimer::singleShot(750, this, [this, gen, target, prog_num]() {
        if (gen != view_generation || !vlc_process || !active_device || is_saving) return;
        if (vlc_process->state() == QProcess::NotRunning) return;

        // Set Target FIRST (Important for proper PID filtering)
        QString target_path = QString("/tuner%1/target").arg(current_tuner_index);
        hdhomerun_device_set_var(active_device, target_path.toStdString().c_str(), target.toStdString().c_str(), NULL, NULL);

        // Set Program SECOND
        if (!prog_num.isEmpty()) {
            hdhomerun_device_set_tuner_program(active_device, prog_num.toStdString().c_str());
        }
        ui->statusbar->showMessage("Streaming to VLC...");
    });
}

// Stops VLC and the tuner's stream without blocking: VLC is asked to quit,
// killed 1.5 s later if it hasn't, and its QProcess deletes itself on exit.
void MainWindow::stop_view()
{
    view_generation++;   // cancels a pending "set target" step from View

    if (vlc_process) {
        QProcess *p = vlc_process;
        vlc_process = nullptr;
        p->disconnect(this);   // its exit must not call back into us
        if (p->state() != QProcess::NotRunning) {
            connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), p, &QObject::deleteLater);
            p->terminate();
            QTimer::singleShot(1500, p, [p]() {
                if (p->state() != QProcess::NotRunning) p->kill();
            });
        } else {
            p->deleteLater();
        }
    }

    if (active_device) {
        QString target_path = QString("/tuner%1/target").arg(current_tuner_index);
        hdhomerun_device_set_var(active_device, target_path.toStdString().c_str(), "none", NULL, NULL);
    }
}

void MainWindow::on_StopButton_clicked()
{
    if (is_seeking) {
        seek_cancel_requested = true;
        return;
    }
    if (is_saving) {
        stop_current_save_operation();
        return;
    }

    stop_view();
    ui->statusbar->showMessage("Stream stopped.");
}

// The user closed VLC themselves.
void MainWindow::handle_vlc_finished(int exitCode, QProcess::ExitStatus exitStatus) {
    Q_UNUSED(exitCode);
    Q_UNUSED(exitStatus);
    if (is_saving) {
        // Don't stop a save (or touch its target) because VLC went away.
        if (vlc_process) { vlc_process->deleteLater(); vlc_process = nullptr; }
        return;
    }
    stop_view();
    ui->statusbar->showMessage("VLC closed; stream stopped.");
}

void MainWindow::on_SeekUpButton_clicked() { perform_seek(1); }
void MainWindow::on_SeekDownButton_clicked() { perform_seek(-1); }

void MainWindow::perform_seek(int direction) {
    if (ui_busy()) return;
    on_StopButton_clicked();
    if (!tuner_selected()) return;
    if (channel_map.isEmpty()) {
        ui->statusbar->showMessage("No channel list for this channel map; can't seek.");
        return;
    }

    // FIX #7: processEvents() below lets clicks through, so lock the UI for
    // the duration of the seek. Stop (button or Space) cancels it.
    is_seeking = true;
    seek_cancel_requested = false;
    set_ui_enabled(false);
    ui->SaveButton->setEnabled(false);

    status_timer->stop();
    clear_tuned_channel_info();   // blank programs/IDs/PLPs as soon as we leave the channel
    ui->ChannelInfo->setText("Scanning...");

    // Step through the channels of the current map, wrapping at either end
    int current_channel = ui->ChannelWheel->value();
    if (current_channel == 0) {
        current_channel = (direction > 0) ? channel_map.numbers().first() : channel_map.numbers().last();
    } else {
        current_channel = next_valid_channel(current_channel, direction, true);
    }
    int start_channel = current_channel;

    bool first_loop = true;
    bool cancelled = false;

    while (true) {
        if (seek_cancel_requested || !tuner_selected()) { cancelled = true; break; }

        if (!first_loop) {
            current_channel = next_valid_channel(current_channel, direction, true);
        }

        if (!first_loop && current_channel == start_channel) {
            ui->statusbar->showMessage("Seek complete: No signals found.");
            break;
        }
        first_loop = false;

        QString cmd = spec_for(current_channel);
        ui->statusbar->showMessage(QString("Seeking... Checking %1").arg(current_channel));
        tune_channel(cmd);

        set_wheel_silently(current_channel);

        bool locked = false;
        for (int i = 0; i < 25; i++) {
            if (seek_cancel_requested || !tuner_selected()) break;

            struct hdhomerun_tuner_status_t status;
            QByteArray raw;
            if (read_status_now(&status, &raw)) {
                const char *raw_s = raw.constData();

                long rssi = parse_db_value(raw_s, "ss=");
                long snr = parse_db_value(raw_s, "snq=");

                colorize_bar(ui->BarStrength, status.signal_strength, rssi, "dBm");
                ui->BarStrength->setValue(status.signal_strength);

                colorize_bar(ui->BarSigQuality, status.signal_to_noise_quality, snr, "dB");
                ui->BarSigQuality->setValue(status.signal_to_noise_quality);

                colorize_bar(ui->BarSymQuality, status.symbol_error_quality, -999, "");
                ui->BarSymQuality->setValue(status.symbol_error_quality);

                QString full_channel_str = QString("%1 (%2)")
                                               .arg(QString::fromUtf8(status.channel))
                                               .arg(QString::fromUtf8(status.lock_str));
                ui->ChannelInfo->setText(full_channel_str);

                if (status.signal_to_noise_quality > 0) {
                    locked = true;
                    break;
                }
            }
            QApplication::processEvents();
            QThread::msleep(100);
        }

        if (locked) {
            ui->statusbar->showMessage(QString("Locked on channel %1").arg(current_channel));
            break;
        }
    }

    if (cancelled) ui->statusbar->showMessage("Seek cancelled.");

    is_seeking = false;
    seek_cancel_requested = false;
    tune_generation++;   // any reading from before the seek is stale
    set_ui_enabled(true);
    ui->SaveButton->setEnabled(true);
    status_timer->start(500);
}

// status_timer tick: ask the poller thread for a reading (never blocks).
// Only one request is outstanding at a time, so a slow device can't make
// requests pile up.
void MainWindow::request_status_poll()
{
    if (poll_in_flight || is_seeking || !poller) return;
    poll_in_flight = true;
    poll_tune_generation = tune_generation;
    QMetaObject::invokeMethod(poller, "poll", Qt::QueuedConnection);
}

void MainWindow::point_poller_at_current_device()
{
    if (is_usb()) {
        device_generation++;
        int adapter = current_usb_adapter;
        int kind = current_usb_kind;
        int gen = device_generation;
        StatusPoller *p = poller;
        QMetaObject::invokeMethod(poller, [p, adapter, kind, gen]() { p->set_usb_device(adapter, kind, gen); },
                                  Qt::QueuedConnection);
        return;
    }
    device_generation++;
    QString dev = device_connect_string();
    int tuner = current_tuner_index;
    int gen = device_generation;
    StatusPoller *p = poller;
    QMetaObject::invokeMethod(poller, [p, dev, tuner, gen]() { p->set_device(dev, tuner, gen); },
                              Qt::QueuedConnection);
}

// Poller result: same display logic as the old update_signal_status(), but
// working only from strings the poller already copied -- no device calls here.
void MainWindow::handle_status_snapshot(TunerSnapshot snap)
{
    poll_in_flight = false;

    // Drop readings for a previous tuner, from before a retune, or mid-seek
    if (snap.generation != device_generation) return;
    if (poll_tune_generation != tune_generation) return;
    if (is_seeking) return;

    if (capture) capture->status_update(snap);   // a 3.0 capture watches for signal drops
    if (!snap.ok) return;

    const struct hdhomerun_tuner_status_t &status = snap.status;
    QByteArray raw = snap.raw_status.toUtf8();
    long rssi = parse_db_value(raw.constData(), "ss=");
    long snr = parse_db_value(raw.constData(), "snq=");
    long status_pps = parse_status_value(raw.constData(), "pps=");

    colorize_bar(ui->BarStrength, status.signal_strength, rssi, "dBm");
    ui->BarStrength->setValue(status.signal_strength);
    colorize_bar(ui->BarSigQuality, status.signal_to_noise_quality, snr, "dB");
    ui->BarSigQuality->setValue(status.signal_to_noise_quality);
    colorize_bar(ui->BarSymQuality, status.symbol_error_quality, -999, "");
    ui->BarSymQuality->setValue(status.symbol_error_quality);

    QString lock_str = QString::fromUtf8(status.lock_str);
    bool locked = (lock_str != "none");

    if (locked) {
        QString full_channel_str = QString("%1 (%2)")
                                       .arg(QString::fromUtf8(status.channel))
                                       .arg(lock_str);
        ui->ChannelInfo->setText(full_channel_str);
    }

    QString ch_str = QString::fromUtf8(status.channel).trimmed();
    QStringList parts = ch_str.split(':');
    int ch_num = -1;
    bool ok;
    for (const QString &part : parts) {
        int val = part.toInt(&ok);
        if (ok && channel_map.contains(val)) { ch_num = val; break; }
        long freq = part.toLong(&ok);
        if (ok && freq > 1000000) { ch_num = frequency_to_channel(freq); break; }
    }
    if (ch_num == -1 && ch_str.startsWith("ch", Qt::CaseInsensitive)) {
        int val = ch_str.mid(2).toInt(&ok);
        if (ok) ch_num = val;
    }

    if (locked && ch_num > 0 && ch_num != ui->ChannelWheel->value()) {
        set_wheel_silently(ch_num);
    }

    bool is_atsc3 = lock_str.contains("atsc3");
    update_stream_ids(snap, is_atsc3);

    long bps = -999;
    long pps = -999;
    if (!snap.debug.isEmpty()) {
        QByteArray dbg = snap.debug.toUtf8();
        const char *flt_ptr = strstr(dbg.constData(), "flt:");
        if (flt_ptr) bps = parse_status_value(flt_ptr, "bps=");
        const char *net_ptr = strstr(dbg.constData(), "net:");
        if (net_ptr) pps = parse_status_value(net_ptr, "pps=");
    }
    if (bps == -999 && pps == -999) pps = status_pps;

    double final_rate_mbps = 0.0;
    if (bps > 0) final_rate_mbps = (double)bps / 1000000.0;
    else if (pps > 0) final_rate_mbps = (double)(pps * 1358 * 8) / 1000000.0;

    if (final_rate_mbps > 0.001) ui->NetworkRate->setText(QString::number(final_rate_mbps, 'f', 3) + " Mbps");
    else ui->NetworkRate->setText("0.000 Mbps");

    if (!snap.target.isEmpty()) ui->NetworkTarget->setText(snap.target);

    update_plp_ui(snap);
    if (locked) {
        update_programs_list(snap.streaminfo);
    } else {
        ui->ProgramBox->clear();
        // Forget the cache, or the list stays empty if the same mux relocks
        ui->ProgramBox->setProperty("last_streaminfo", QString());
    }

    bool is_tech_model = (rssi != -999);
    bool show_l1 = is_atsc3 && is_tech_model;

    if (ui->L1CopyButton && ui->L1InfoButton) {
        ui->L1CopyButton->setVisible(show_l1);
        ui->L1InfoButton->setVisible(show_l1);

        if (ui->A3SaveTypeBox && ui->A3SaveTypeLabel) {
            ui->A3SaveTypeBox->setVisible(show_l1);
            ui->A3SaveTypeLabel->setVisible(show_l1);
        }

        if (show_l1 && !snap.l1detail.isEmpty()) {
            current_l1_string = snap.l1detail.trimmed();
        }
    }
}

// Blank everything that belongs to the channel we're tuning away from.
void MainWindow::clear_tuned_channel_info()
{
    ui->ChannelInfo->clear();
    current_l1_string.clear();
    ui->TSIDBox->setText("Not Set");
    if (ui->SLTBSIDBox) {
        ui->SLTBSIDBox->setText("Not Set");
        ui->SLTBSIDBox->setStyleSheet(QString());
        ui->TSIDBox->setStyleSheet(QString());
    }

    ui->ProgramBox->blockSignals(true);
    ui->ProgramBox->clear();
    ui->ProgramBox->blockSignals(false);
    ui->ProgramBox->setProperty("last_streaminfo", QString());

    last_plp_freq = "";
    if (ui->PLPList) ui->PLPList->clear();
    if (ui->PLPCopyButton) ui->PLPCopyButton->setVisible(false);
}

// ATSC 1.0: one "TSID" box across the row.
// ATSC 3.0: the row splits into "L1D BSID" (plpinfo bsid=, as reported from
// L1-Detail) and "SLT BSID" (streaminfo tsid=, from the LLS SLT) -- the same
// sources the L1 detail parser uses. A mismatch is highlighted, as in RENDER.
void MainWindow::update_stream_ids(const TunerSnapshot &snap, bool is_atsc3)
{
    auto fmt = [](long v) { return QString("%1 (0x%2)").arg(v).arg(v, 4, 16, QChar('0')); };
    auto parse = [this](const QString &src, const char *key) -> long {
        if (src.isEmpty()) return -999;
        QByteArray b = src.toUtf8();
        return parse_status_value(b.constData(), key);
    };

    ui->LabelTSID->setText(is_atsc3 ? "L1D BSID" : "TSID");
    if (ui->LabelSLTBSID) ui->LabelSLTBSID->setVisible(is_atsc3);
    if (ui->SLTBSIDBox) ui->SLTBSIDBox->setVisible(is_atsc3);

    if (!is_atsc3) {
        ui->TSIDBox->setStyleSheet(QString());
        long tsid = parse(snap.streaminfo, "tsid=");
        if (tsid != -999) ui->TSIDBox->setText(fmt(tsid));
        return;
    }

    long l1d = parse(snap.plpinfo, "bsid=");
    long slt = parse(snap.streaminfo, "tsid=");
    if (l1d != -999) ui->TSIDBox->setText(fmt(l1d));
    if (slt != -999 && ui->SLTBSIDBox) ui->SLTBSIDBox->setText(fmt(slt));

    bool mismatch = (l1d != -999 && slt != -999 && l1d != slt);
    QString warn = mismatch ? "QLineEdit { background: #fff59d; color: black; }" : QString();
    QString tip = mismatch ? "L1D BSID and SLT BSID differ" : QString();
    ui->TSIDBox->setStyleSheet(warn);
    ui->TSIDBox->setToolTip(tip);
    if (ui->SLTBSIDBox) {
        ui->SLTBSIDBox->setStyleSheet(warn);
        ui->SLTBSIDBox->setToolTip(tip);
    }
}

void MainWindow::update_programs_list(const QString &info_str)
{
    if (info_str.isEmpty()) return;
    if (ui->ProgramBox->property("last_streaminfo").toString() == info_str) return;

    QString current_selection = ui->ProgramBox->currentText();
    ui->ProgramBox->blockSignals(true);
    ui->ProgramBox->clear();

    QStringList lines = info_str.split('\n');
    for (const QString &line : lines) {
        QString number = program_number_from_line(line);
        if (!number.isEmpty()) {
            ui->ProgramBox->addItem(line.trimmed(), number);   // number kept as item data
            if (line.contains("(encrypted)")) {   // red, as in the TUI
                ui->ProgramBox->setItemData(ui->ProgramBox->count() - 1, kBadColor, Qt::ForegroundRole);
            }
        }
    }

    int idx = ui->ProgramBox->findText(current_selection);
    if (idx != -1) ui->ProgramBox->setCurrentIndex(idx);

    ui->ProgramBox->setProperty("last_streaminfo", info_str);
    ui->ProgramBox->blockSignals(false);
}

void MainWindow::on_PLPCopyButton_clicked() {
    if (!tuner_selected()) return;
    QString plpinfo;
    if (is_usb()) {
        poller->with_usb_tuner([&plpinfo](struct tuner *t) {
            const char *s = NULL;
            if (tuner_get_plpinfo(t, &s) > 0 && s) plpinfo = QString::fromUtf8(s);
        });
    } else {
        plpinfo = read_tuner_var(active_device, current_tuner_index, "plpinfo");
    }
    if (plpinfo.isEmpty()) {
        ui->statusbar->showMessage("Couldn't read PLP info from the tuner.");
        return;
    }
    QGuiApplication::clipboard()->setText(plpinfo);
    ui->statusbar->showMessage("PLP Info copied to clipboard.");
}
void MainWindow::on_L1CopyButton_clicked() {
    if (current_l1_string.isEmpty()) {
        ui->statusbar->showMessage("No L1 string from the tuner yet.");
        return;
    }
    QGuiApplication::clipboard()->setText(current_l1_string);
    ui->statusbar->showMessage("L1 String copied to clipboard.");
}
void MainWindow::on_L1InfoButton_clicked() {
    if (!tuner_selected()) {
        QMessageBox::warning(this, "L1 Detail Info", "Not connected to a tuner.");
        return;
    }

    // 1. Collect Data
    struct l1_detail_info* detail_info = create_l1_detail_info(MAX_DISPLAY_LINES);
    if (!detail_info) {
        QMessageBox::warning(this, "L1 Detail Info", "Out of memory.");
        return;
    }

    int rc = -1;
    if (is_usb()) {
        // On the status poller's thread, which has the USB tuner open
        poller->with_usb_tuner([&rc, detail_info](struct tuner *t) {
            rc = collect_atsc3_details(t, detail_info);
        });
    } else {
        // A fresh connection, like the status and save threads use, through
        // the tuner layer (tuner_qui.c) that l1_details.c is written for
        struct tuner_info info;
        memset(&info, 0, sizeof(info));
        info.kind = TUNER_KIND_HDHR;
        info.tuner_index = current_tuner_index;
        snprintf(info.addr, sizeof(info.addr), "%s", device_connect_string().toUtf8().constData());
        struct tuner *t = tuner_open(&info);
        if (!t) {
            free_l1_detail_info(detail_info);
            QMessageBox::warning(this, "L1 Detail Info", "Couldn't open a connection to the tuner.");
            return;
        }
        rc = collect_atsc3_details(t, detail_info);
        tuner_close(t);
    }
    if (rc != 0 || detail_info->line_count == 0) {
        free_l1_detail_info(detail_info);
        QMessageBox::warning(this, "L1 Detail Info",
                             rc != 0 ? "The tuner didn't return any PLP info. Is it locked to an ATSC 3.0 signal?"
                                     : "The tuner returned no L1 details.");
        return;
    }

    QString display_text;
    for (int i = 0; i < detail_info->line_count; i++) {
        QString line = QString::fromUtf8(detail_info->display_lines[i]);
        if (line == "__HLINE__") display_text += "--------------------------------------------------\n";
        else display_text += line + "\n";
    }
    free_l1_detail_info(detail_info);

    // 2. Setup Dialog UI
    QDialog *dialog = new QDialog(this);
    dialog->setWindowTitle("L1 Detail Info");
    dialog->resize(600, 700);

    QVBoxLayout *layout = new QVBoxLayout(dialog);

    QTextEdit *textBox = new QTextEdit(dialog);
    textBox->setReadOnly(true);
    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    textBox->setFont(fixedFont);
    textBox->setText(display_text);
    layout->addWidget(textBox);

    QHBoxLayout *btnLayout = new QHBoxLayout();

    QPushButton *btnCopy = new QPushButton("Copy to Clipboard", dialog);
    QPushButton *btnSave = new QPushButton("Save to File", dialog);
    QPushButton *btnClose = new QPushButton("Close", dialog);

    btnLayout->addWidget(btnCopy);
    btnLayout->addWidget(btnSave);
    btnLayout->addStretch();
    btnLayout->addWidget(btnClose);
    layout->addLayout(btnLayout);

    connect(btnCopy, &QPushButton::clicked, btnCopy, [textBox, btnCopy]() {
        QClipboard *clipboard = QGuiApplication::clipboard();
        clipboard->setText(textBox->toPlainText());
        btnCopy->setText("Copied!");
        QTimer::singleShot(1000, btnCopy, [btnCopy](){ btnCopy->setText("Copy to Clipboard"); });
    });

    connect(btnSave, &QPushButton::clicked, [textBox, this, dialog]() {
        QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
        QString suggestName = QString("L1-Detail-%1.txt").arg(timestamp);
        QString initialPath = QDir(save_directory).filePath(suggestName);

        QString fileName = QFileDialog::getSaveFileName(dialog, "Save L1 Details", initialPath, "Text Files (*.txt);;All Files (*)");

        if (!fileName.isEmpty()) {
            QFile file(fileName);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&file);
                out << textBox->toPlainText();
                file.close();
            }
        }
    });

    connect(btnClose, &QPushButton::clicked, dialog, &QDialog::accept);

    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

// ------------------------------------------------------------------ standard

QString MainWindow::spec_for(int channel) const
{
    switch (forced_standard.value(channel, STD_AUTO)) {
    case STD_ATSC1: return QString("8vsb:%1").arg(channel);
    case STD_ATSC3: return QString("atsc3:%1").arg(channel);   // PLP 0, until others are ticked
    default:        return QString("auto:%1").arg(channel);
    }
}

// The drop-down and the channel field's colour, for this channel: green for
// ATSC 3.0, lavender for ATSC 1.0 (as in QUI Collector), plain for Auto
void MainWindow::show_standard(int channel)
{
    int std = channel > 0 ? forced_standard.value(channel, STD_AUTO) : STD_AUTO;
    ui->StandardBox->setCurrentIndex(std);
    ui->StandardBox->setEnabled(channel > 0 && ui->ChannelWheel->isEnabled());
}

// From the drop-down or Ctrl+0/1/3: set the current channel's standard and
// retune it
void MainWindow::set_standard(int standard)
{
    int ch = ui->ChannelWheel->value();
    if (ch <= 0 || !ui->ChannelWheel->isEnabled()) {
        show_standard(ch);
        return;
    }
    if (standard == STD_AUTO) forced_standard.remove(ch);
    else forced_standard.insert(ch, standard);
    show_standard(ch);
    on_ChannelWheel_valueChanged(ch);
}
