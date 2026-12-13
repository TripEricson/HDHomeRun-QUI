/*
 * collector_window.cpp
 *
 * QUI Collector's window. Scan (Z) goes through the selected channels
 * in order: tune, wait for a lock, (ATSC 3.0) ask for the PLPs, and run a
 * CaptureSession from hdhr_core, as the QUI's Save does; each channel is
 * unselected when it's done. When not scanning, clicking a channel tunes to
 * it so the meters show it.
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

#include "collector_window.h"
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QPainter>
#include <QActionGroup>
#include <QDebug>
#include <QMenu>
#include <QRegularExpression>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QStatusBar>
#include <QStyle>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

extern "C" {
#include "tuner.h"
}

// Meter and cell colours: the QUI's, so the two programs look alike
static const char *kGreen = "#4CAF50";
static const char *kYellow = "#FFEB3B";
static const char *kRed = "#F44336";
static const char *kGrey = "#9E9E9E";

// Row colours: selected; the channel being captured or metered (orange when
// it's also selected, pale yellow when not)
static const QColor kSelectedColor(110, 180, 245);
static const QColor kActiveSelectedColor(255, 159, 67);
static const QColor kActiveColor(255, 233, 150);

// AtscInfo's thresholds
static const char *strength_color(int v) { return v > 74 ? kGreen : v > 49 ? kYellow : kRed; }
static const char *quality_color(int v)  { return v > 69 ? kGreen : v > 49 ? kYellow : kRed; }

CollectorWindow::CollectorWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QString("QUI Collector v%1").arg(QApplication::applicationVersion()));
    settings.load();
    build_ui();
    rebuild_channel_tables();

    qRegisterMetaType<TunerSnapshot>("TunerSnapshot");
    poller_thread = new QThread(this);
    poller = new StatusPoller;
    poller->moveToThread(poller_thread);
    connect(poller, &StatusPoller::snapshot_ready, this, &CollectorWindow::handle_snapshot);
    poller_thread->start();

    poll_timer = new QTimer(this);
    poll_timer->setInterval(500);
    connect(poll_timer, &QTimer::timeout, this, [this]() {
        if (poll_in_flight) return;
        poll_in_flight = true;
        poll_tune_generation = tune_generation;
        QMetaObject::invokeMethod(poller, "poll", Qt::QueuedConnection);
    });

    // Z starts the capture scan and Enter the PAT scan; Esc stops either.
    // Space selects or unselects the metered channel.
    QShortcut *z = new QShortcut(QKeySequence(Qt::Key_Z), this);
    connect(z, &QShortcut::activated, this, [this]() { if (scan_button->isEnabled()) start_scan(); });
    for (int key : { int(Qt::Key_Return), int(Qt::Key_Enter) }) {
        QShortcut *enter = new QShortcut(QKeySequence(key), this);
        connect(enter, &QShortcut::activated, this, [this]() { if (pat_button->isEnabled()) start_pat_scan(); });
    }
    QShortcut *esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, &CollectorWindow::stop_pressed);
    QShortcut *space = new QShortcut(QKeySequence(Qt::Key_Space), this);
    connect(space, &QShortcut::activated, this, &CollectorWindow::toggle_metered_selection);

    // Up and Down move the metered row through the channels (19 -> 20 goes
    // to the top of the right column); Left and Right jump between columns.
    // Not while scanning. Shortcuts, so the tuner drop-down doesn't take them.
    auto arrow = [this](int key, int step_kind) {
        QShortcut *sc = new QShortcut(QKeySequence(key), this);
        connect(sc, &QShortcut::activated, this, [this, step_kind]() { step_metering(step_kind); });
    };
    arrow(Qt::Key_Up, 0);
    arrow(Qt::Key_Down, 1);
    arrow(Qt::Key_Left, 2);
    arrow(Qt::Key_Right, 3);

    QTimer::singleShot(0, this, &CollectorWindow::refresh_tuners);
}

CollectorWindow::~CollectorWindow()
{
    if (discover_thread) {
        discover_thread->disconnect(this);
        discover_thread->wait();
        delete discover_thread;
    }
    poll_timer->stop();
    if (capture) {
        // Its destructor stops the capture and tunes back, without signals
        capture->disconnect(this);
        delete capture;
        capture = nullptr;
    }
    close_control();
    poller_thread->quit();
    poller_thread->wait();
    delete poller;
}

// ------------------------------------------------------------------ layout

void CollectorWindow::build_ui()
{
    QWidget *central = new QWidget(this);
    QVBoxLayout *main = new QVBoxLayout(central);

    // Tuner: [drop-down] [refresh] ............ [settings]
    QHBoxLayout *top = new QHBoxLayout;
    top->addWidget(new QLabel("Tuner:", this));
    tuner_box = new QComboBox(this);
    tuner_box->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    tuner_box->setMinimumContentsLength(28);
    connect(tuner_box, QOverload<int>::of(&QComboBox::activated), this, &CollectorWindow::tuner_chosen);
    top->addWidget(tuner_box);
    refresh_button = new QToolButton(this);
    refresh_button->setIcon(QIcon::fromTheme("view-refresh", style()->standardIcon(QStyle::SP_BrowserReload)));
    refresh_button->setToolTip("Look for tuners again");
    connect(refresh_button, &QToolButton::clicked, this, &CollectorWindow::refresh_tuners);
    top->addWidget(refresh_button);
    top->addStretch(1);
    settings_button = new QToolButton(this);
    settings_button->setText("Settings");
    settings_button->setIcon(QIcon::fromTheme("configure", style()->standardIcon(QStyle::SP_FileDialogDetailedView)));
    settings_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    settings_button->setToolTip("Capture length, save folder, channels, ...");
    connect(settings_button, &QToolButton::clicked, this, &CollectorWindow::open_settings);
    top->addWidget(settings_button);
    main->addLayout(top);

    // Scan Status | Meters, as in AtscInfo
    QHBoxLayout *middle = new QHBoxLayout;
    QGroupBox *status_box = new QGroupBox("Scan Status", this);
    QGridLayout *sg = new QGridLayout(status_box);
    // Status: its text in a bar that fills as the current capture runs.
    // Progress (the whole scan) is two rows down, with Channel between.
    status_bar_line = new QProgressBar(this);
    status_bar_line->setTextVisible(true);
    channel_label = new QLabel("-", this);
    scan_progress = new QProgressBar(this);
    scan_progress->setRange(0, 1);
    scan_progress->setValue(0);
    scan_progress->setFormat("No scan yet");
    QString bar_style = "QProgressBar { text-align: center; color: black; border: 1px solid gray; border-radius: 3px; }"
                        " QProgressBar::chunk { background-color: #A5D6A7; }";
    status_bar_line->setStyleSheet(bar_style);
    scan_progress->setStyleSheet(QString(bar_style).replace("#A5D6A7", "#90CAF9"));
    sg->addWidget(new QLabel("Status:", this), 0, 0);
    sg->addWidget(status_bar_line, 0, 1);
    sg->addWidget(new QLabel("Channel:", this), 1, 0);
    sg->addWidget(channel_label, 1, 1);
    sg->addWidget(new QLabel("Progress:", this), 2, 0);
    sg->addWidget(scan_progress, 2, 1);
    show_status("Idle");
    sg->setColumnStretch(1, 1);
    middle->addWidget(status_box, 1);

    QGroupBox *meter_box = new QGroupBox("Meters", this);
    QGridLayout *mg = new QGridLayout(meter_box);
    strength_bar = new QProgressBar(this);
    quality_bar = new QProgressBar(this);
    symbol_bar = new QProgressBar(this);
    const char *names[] = { "Signal Strength:", "Signal Quality:", "Symbol Quality:" };
    QProgressBar *bars[] = { strength_bar, quality_bar, symbol_bar };
    for (int i = 0; i < 3; i++) {
        bars[i]->setRange(0, 100);
        bars[i]->setValue(0);
        color_meter(bars[i], kGrey);
        mg->addWidget(new QLabel(names[i], this), i, 0);
        mg->addWidget(bars[i], i, 1);
    }
    mg->setColumnStretch(1, 1);
    middle->addWidget(meter_box, 1);
    main->addLayout(middle);

    // Channels: two tables side by side
    QGroupBox *channel_box = new QGroupBox("Channels", this);
    QHBoxLayout *cl = new QHBoxLayout(channel_box);
    left_table = make_table();
    right_table = make_table();
    left_delegate = static_cast<ActiveRowDelegate *>(left_table->itemDelegate());
    right_delegate = static_cast<ActiveRowDelegate *>(right_table->itemDelegate());
    cl->addWidget(left_table);
    cl->addWidget(right_table);
    main->addWidget(channel_box, 1);

    // [Select All] [Select None] ............ [Scan (Z)] [Stop]
    QHBoxLayout *bottom = new QHBoxLayout;
    select_all_button = new QPushButton("Select All", this);
    select_none_button = new QPushButton("Select None", this);
    connect(select_all_button, &QPushButton::clicked, this, [this]() { left_table->selectAll(); right_table->selectAll(); });
    connect(select_none_button, &QPushButton::clicked, this, [this]() { left_table->clearSelection(); right_table->clearSelection(); });
    bottom->addWidget(select_all_button);
    bottom->addWidget(select_none_button);
    bottom->addStretch(1);
    scan_button = new QPushButton("Scan (Z)", this);
    scan_button->setIcon(QIcon::fromTheme("media-playback-start", style()->standardIcon(QStyle::SP_MediaPlay)));
    scan_button->setToolTip("Capture each selected channel in turn (Z)");
    pat_button = new QPushButton("PAT Scan (Enter)", this);
    pat_button->setIcon(QIcon::fromTheme("edit-find", style()->standardIcon(QStyle::SP_FileDialogContentsView)));
    pat_button->setToolTip("Read the TSID and programs of each selected channel, without capturing (Enter)");
    stop_button = new QPushButton("Stop", this);
    stop_button->setIcon(QIcon::fromTheme("media-playback-stop", style()->standardIcon(QStyle::SP_MediaStop)));
    stop_button->setEnabled(false);
    connect(scan_button, &QPushButton::clicked, this, &CollectorWindow::start_scan);
    connect(pat_button, &QPushButton::clicked, this, &CollectorWindow::start_pat_scan);
    connect(stop_button, &QPushButton::clicked, this, &CollectorWindow::stop_pressed);
    bottom->addWidget(pat_button);
    bottom->addWidget(scan_button);
    bottom->addWidget(stop_button);
    main->addLayout(bottom);

    setCentralWidget(central);
    statusBar()->showMessage("Looking for tuners...");
    resize(940, 760);   // and taller if the style needs it: fit_window_to_tables()
}

QTableWidget *CollectorWindow::make_table()
{
    QTableWidget *t = new QTableWidget(0, NUM_COLS, this);
    // AtscInfo's headers, two lines each
    t->setHorizontalHeaderLabels({ "RF\nCh", "Status", "Sig\nStr", "Sig\nQual", "TSID", "Call", "Pro-\ngrams" });
    t->horizontalHeaderItem(COL_STRENGTH)->setToolTip("Signal strength");
    t->horizontalHeaderItem(COL_QUALITY)->setToolTip("Signal quality");
    t->horizontalHeaderItem(COL_TSID)->setToolTip("Transport stream ID (ATSC 3.0: the SLT's BSID), from the tuner's stream info");
    t->horizontalHeaderItem(COL_CALL)->setToolTip("Call sign for the TSID, from tsid_calls.conf");
    t->horizontalHeaderItem(COL_PROGRAMS)->setToolTip("Number of programs; point at it for the list");
    ActiveRowDelegate *d = new ActiveRowDelegate(t);
    t->setItemDelegate(d);
    t->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(t, &QTableWidget::customContextMenuRequested, this, [this, t](const QPoint &pos) { channel_menu(t, pos); });
    connect(t, &QTableWidget::cellClicked, this, [this, t](int row, int) { channel_clicked(t, row); });
    t->verticalHeader()->hide();
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::MultiSelection);   // a click selects / unselects
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setFocusPolicy(Qt::NoFocus);
    t->setAlternatingRowColors(true);
    t->setWordWrap(false);
    QHeaderView *h = t->horizontalHeader();
    h->setSectionResizeMode(QHeaderView::ResizeToContents);
    h->setSectionResizeMode(COL_STATUS, QHeaderView::Stretch);
    h->setHighlightSections(false);
    h->setDefaultAlignment(Qt::AlignCenter);
    int row_h = t->fontMetrics().height() + 6;
    t->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    t->verticalHeader()->setDefaultSectionSize(row_h);
    connect(t->selectionModel(), &QItemSelectionModel::selectionChanged, this, &CollectorWindow::update_scan_button);
    return t;
}

// The listed channels, split in two: the first half (rounded up) on the
// left, so 2-36 gives 2-19 and 20-36.
void CollectorWindow::rebuild_channel_tables()
{
    channels = CollectorSettings::parse_channels(settings.channels);
    int left_count = (channels.size() + 1) / 2;
    left_table->setRowCount(left_count);
    right_table->setRowCount(channels.size() - left_count);
    for (int i = 0; i < channels.size(); i++) {
        QTableWidget *t = i < left_count ? left_table : right_table;
        int row = i < left_count ? i : i - left_count;
        for (int c = 0; c < NUM_COLS; c++) {
            QTableWidgetItem *it = new QTableWidgetItem;
            it->setData(Qt::TextAlignmentRole, c == COL_STATUS ? int(Qt::AlignLeft | Qt::AlignVCenter) : int(Qt::AlignCenter));
            t->setItem(row, c, it);
        }
        t->item(row, COL_CHANNEL)->setText(QString::number(channels[i]));
        t->item(row, COL_STATUS)->setText("Not Scanned");
    }
    for (int c : channels) show_standard(c);   // forced standards outlive a rebuild (a new tuner, new settings)
    // Fit the rows without scrolling where the screen allows
    for (QTableWidget *t : { left_table, right_table }) {
        int h = t->horizontalHeader()->sizeHint().height() + t->verticalHeader()->defaultSectionSize() * left_count + 2 * t->frameWidth();
        t->setMinimumHeight(qMin(h, 600));
    }
    update_scan_button();
    if (isVisible()) QTimer::singleShot(0, this, &CollectorWindow::fit_window_to_tables);
}

void CollectorWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    QTimer::singleShot(0, this, &CollectorWindow::fit_window_to_tables);
}

// Row heights depend on the desktop's style and font, so measure once the
// window is laid out: if a table would scroll, make the window that much
// taller, as far as the screen allows.
void CollectorWindow::fit_window_to_tables()
{
    int deficit = 0;
    for (QTableWidget *t : { left_table, right_table })
        deficit = qMax(deficit, t->verticalHeader()->length() - t->viewport()->height());
    if (deficit <= 0) return;
    int frame = frameGeometry().height() - height();   // title bar and borders
    int room = screen() ? screen()->availableGeometry().height() - frame : height() + deficit;
    resize(width(), qMin(height() + deficit + 2, qMax(height(), room)));
}

QTableWidget *CollectorWindow::table_for(int channel, int *row) const
{
    int i = channels.indexOf(channel);
    if (i < 0) return nullptr;
    int left_count = (channels.size() + 1) / 2;
    *row = i < left_count ? i : i - left_count;
    return i < left_count ? left_table : right_table;
}

void CollectorWindow::set_cell(int channel, int column, const QString &text, const QColor &background)
{
    int row = 0;
    QTableWidget *t = table_for(channel, &row);
    if (!t) return;
    QTableWidgetItem *it = t->item(row, column);
    it->setText(text);
    if (background.isValid()) {
        it->setBackground(background);
        it->setForeground(QColor(Qt::black));
    } else {
        it->setData(Qt::BackgroundRole, QVariant());
        it->setData(Qt::ForegroundRole, QVariant());
    }
}

QVector<int> CollectorWindow::selected_channels() const
{
    QVector<int> out;
    int left_count = (channels.size() + 1) / 2;
    for (int i = 0; i < channels.size(); i++) {
        QTableWidget *t = i < left_count ? left_table : right_table;
        int row = i < left_count ? i : i - left_count;
        if (t->selectionModel()->isRowSelected(row, QModelIndex())) out.append(channels[i]);
    }
    return out;
}

void CollectorWindow::update_scan_button()
{
    int n = selected_channels().size();
    scan_button->setEnabled(!scanning && n > 0 && !tuners.isEmpty());
    scan_button->setText(n > 0 ? QString("Scan %1 (Z)").arg(n) : QString("Scan (Z)"));
    // USB tuners give stream info for ATSC 1.0 only, for now
    const TunerEntry *t = current_tuner();
    pat_button->setEnabled(!scanning && n > 0 && t);
    pat_button->setToolTip(t && t->usb ? "Read the TSID and programs of each selected channel, without capturing (Enter).\n"
                                         "On this USB tuner, ATSC 1.0 only for now."
                                       : "Read the TSID and programs of each selected channel, without capturing (Enter)");
}

// ------------------------------------------------------------------ tuners

// Same discovery as the QUI (USB tuners, then HDHomeRuns, plus the
// addresses remembered there), on a background thread.
void CollectorWindow::refresh_tuners()
{
    if (discover_thread || scanning) return;
    tuner_box->setEnabled(false);
    refresh_button->setEnabled(false);
    statusBar()->showMessage("Looking for tuners...");

    auto result = std::make_shared<QList<FoundDevice>>();
    QStringList ips = load_remembered_ips();
    discover_thread = QThread::create([result, ips]() { *result = discover_all_devices(ips); });
    connect(discover_thread, &QThread::finished, this, [this, result]() {
        discover_thread->deleteLater();
        discover_thread = nullptr;
        refresh_button->setEnabled(true);

        QString previous = tuner_box->currentData().toString();
        if (previous.isEmpty()) previous = QSettings("HDHomeRunQUI", "QUICollector").value("tuner").toString();
        tuners.clear();
        tuner_box->clear();
        for (const FoundDevice &d : *result) {
            if (d.usb_adapter >= 0) {
                TunerEntry e;
                e.name = e.label = d.device_id;
                e.tuner = d.usb_adapter;
                e.usb_kind = d.usb_kind;
                e.usb = true;
                tuners.append(e);
            } else {
                for (int t = 0; t < d.tuner_count; t++) {
                    TunerEntry e;
                    e.name = QString("%1-%2").arg(d.device_id).arg(t);
                    e.label = QString("%1 (%2)").arg(e.name, d.ip);
                    e.ip = d.ip;
                    e.tuner = t;
                    tuners.append(e);
                }
            }
        }
        for (const TunerEntry &e : tuners) tuner_box->addItem(e.label, e.name);

        if (tuners.isEmpty()) {
            tuner_box->addItem("No tuners found");
            tuner_box->setEnabled(false);
            statusBar()->showMessage("No tuners found. Press the refresh button to look again.");
            update_scan_button();
            return;
        }
        // Only one tuner: nothing to choose, so the drop-down is greyed out
        tuner_box->setEnabled(tuners.size() > 1);
        int idx = qMax(0, tuner_box->findData(previous));
        tuner_box->setCurrentIndex(idx);
        statusBar()->showMessage(QString("Found %1 tuner%2.").arg(tuners.size()).arg(tuners.size() == 1 ? "" : "s"));
        tuner_chosen(idx);
    });
    discover_thread->start();
}

void CollectorWindow::tuner_chosen(int index)
{
    if (index < 0 || index >= tuners.size() || scanning) return;
    current_index = index;
    const TunerEntry e = tuners[index];
    QSettings("HDHomeRunQUI", "QUICollector").setValue("tuner", e.name);
    // Another tuner: the results shown were for the old one
    if (e.name != shown_tuner) {
        if (!shown_tuner.isEmpty()) {
            rebuild_channel_tables();
            left_table->clearSelection();
            right_table->clearSelection();
            scan_progress->setRange(0, 1);
            scan_progress->setValue(0);
            scan_progress->setFormat("No scan yet");
        }
        shown_tuner = e.name;
    }
    metering_channel = 0;
    set_active_channel(0);
    channel_label->setText("-");

    close_control();
    device_generation++;
    int gen = device_generation;
    StatusPoller *p = poller;
    if (e.usb) {
        int adapter = e.tuner, kind = e.usb_kind;
        channel_map_name = "us-bcast";
        QMetaObject::invokeMethod(poller, [p, adapter, kind, gen]() { p->set_usb_device(adapter, kind, gen); }, Qt::QueuedConnection);
    } else {
        // Our own connection for tuning; the poller has its own for status
        control = hdhomerun_device_create_from_str(e.ip.toUtf8().constData(), NULL);
        if (control) hdhomerun_device_set_tuner(control, e.tuner);
        QString map = read_tuner_var(control, e.tuner, "channelmap").trimmed().section(' ', 0, 0);
        channel_map_name = map.isEmpty() ? QString("us-bcast") : map;
        QString ip = e.ip;
        int tuner = e.tuner;
        QMetaObject::invokeMethod(poller, [p, ip, tuner, gen]() { p->set_device(ip, tuner, gen); }, Qt::QueuedConnection);
    }
    set_meters(false, 0, 0, 0);
    poll_timer->start();
    update_scan_button();
}

const CollectorWindow::TunerEntry *CollectorWindow::current_tuner() const
{
    return (current_index >= 0 && current_index < tuners.size()) ? &tuners[current_index] : nullptr;
}

void CollectorWindow::close_control()
{
    if (control) {
        hdhomerun_device_destroy(control);
        control = nullptr;
    }
}

// Tunes the chosen tuner to a channel spec ("auto:33", "atsc3:593000000:0+1")
void CollectorWindow::tune(const QString &spec)
{
    const TunerEntry *e = current_tuner();
    if (!e) return;
    tune_generation++;   // readings from before this are stale
    if (e->usb) {
        QByteArray b = spec.toUtf8();
        int r = -1;
        poller->with_usb_tuner([&b, &r](struct tuner *t) { r = tuner_set_channel(t, b.constData()); });
        if (r <= 0) statusBar()->showMessage(QString("Couldn't tune %1 to %2; is another program using it?").arg(e->name, spec));
    } else if (control) {
        if (hdhomerun_device_set_tuner_channel(control, spec.toUtf8().constData()) <= 0)
            statusBar()->showMessage(QString("%1 didn't accept channel %2.").arg(e->name, spec));
    }
}

// "0: ... lock=1" lines -> the PLPs that are locked
QList<int> CollectorWindow::locked_plps(const QString &plpinfo)
{
    QList<int> out;
    static const QRegularExpression plp_line("^\\s*(\\d+):");
    for (const QString &line : plpinfo.split('\n')) {
        QRegularExpressionMatch m = plp_line.match(line);
        if (m.hasMatch() && line.contains("lock=1")) out.append(m.captured(1).toInt());
    }
    return out;
}

void CollectorWindow::handle_snapshot(TunerSnapshot snap)
{
    poll_in_flight = false;
    if (snap.generation != device_generation) return;
    if (poll_tune_generation != tune_generation) return;   // from before the last retune

    bool locked = snap.ok && strcmp(snap.status.lock_str, "none") != 0;
    bool atsc3 = locked && QString(snap.status.lock_str).contains("atsc3");
    if (snap.ok) last_raw_status = snap.raw_status;
    if (!snap.ok) set_meters(false, 0, 0, 0);
    else set_meters(locked, snap.status.signal_strength, snap.status.signal_to_noise_quality,
                    snap.status.symbol_error_quality, snap.raw_status);

    // Channel: "34 (atsc3, PLPs 0, 1)" -- the PLPs locked right now
    if (active_channel) {
        QString text;
        if (!locked) text = QString("%1 (no lock)").arg(active_channel);
        else if (atsc3) {
            QStringList ids;
            for (int p : locked_plps(snap.plpinfo)) ids << QString::number(p);
            text = QString("%1 (atsc3, %2)").arg(active_channel)
                       .arg(ids.isEmpty() ? QString("no PLPs") : QString("PLP%1 %2").arg(ids.size() > 1 ? "s" : "", ids.join(", ")));
        } else text = QString("%1 (%2)").arg(active_channel).arg(snap.status.lock_str);
        channel_label->setText(text);
    }

    // Metering (not scanning): the row follows the meters, and keeps the
    // last values when you move on, until it's scanned or metered again
    if (!scanning) {
        if (metering_channel && snap.ok)
            show_signal_cells(metering_channel, snap.status.signal_strength, snap.status.signal_to_noise_quality, snap.raw_status);
        return;
    }

    // The scanned channel's row shows what the meters show, and keeps the
    // last reading when the scan moves on
    if (scan_channel && snap.ok && (state == WAIT_LOCK || state == WAIT_PLPS || state == CAPTURING || state == WAIT_INFO))
        show_signal_cells(scan_channel, snap.status.signal_strength, snap.status.signal_to_noise_quality, snap.raw_status);
    // TSID, call and programs from the stream info (USB tuners: ATSC 1.0), in either scan
    const TunerEntry *te = current_tuner();
    if (scan_channel && locked && te && !snap.streaminfo.isEmpty() && state != IDLE)
        show_stream_info(scan_channel, snap.streaminfo, QString(snap.status.lock_str).contains("atsc3"));

    if (state == WAIT_LOCK) {
        // A lock with some quality, two readings in a row; on ATSC 3.0 also
        // a PLP decoding, so the PLP list is there to choose from
        bool ready = locked && snap.status.signal_to_noise_quality > 0;
        if (ready && atsc3) ready = !locked_plps(snap.plpinfo).isEmpty();
        ready_count = ready ? ready_count + 1 : 0;
        bool timed_out = QDateTime::currentMSecsSinceEpoch() - tuned_at_ms > settings.lock_timeout_sec * 1000LL;
        if (ready_count >= 2 || (timed_out && locked)) {
            if (pat_scan) {
                state = WAIT_INFO;
                info_started_ms = QDateTime::currentMSecsSinceEpoch();
                info_stable_since_ms = 0;
                last_info.clear();
                set_status_cell(scan_channel, "Reading stream info");
                show_status(QString("Channel %1: reading the stream info...").arg(scan_channel));
                check_info(snap);
            } else begin_capture(snap);
        }
        else if (timed_out) {
            nolock_count++;
            channel_done("No Lock");
        }
        return;
    }

    if (state == WAIT_PLPS) {
        check_plps(snap);
        return;
    }

    if (state == WAIT_INFO) {
        check_info(snap);
        return;
    }

    if (state == CAPTURING && capture) {
        capture->status_update(snap);   // a 3.0 capture watches for signal drops
    }
}

// The dBm or dB figure after a percentage in the raw status, as the
// HDHomeRun's DEV models and the USB tuners give them: "ss=80(-45 dBm)",
// "snq=90(24dB)". Missing: -999.
static long raw_db(const QString &raw, const char *key)
{
    static const QRegularExpression ss("(?:^|\\s)ss=\\d+\\(\\s*(-?\\d+)"), snq("(?:^|\\s)snq=\\d+\\(\\s*(-?\\d+)");
    QRegularExpressionMatch m = (QLatin1String(key) == QLatin1String("ss") ? ss : snq).match(raw);
    return m.hasMatch() ? m.captured(1).toLong() : -999;
}

// A row's Sig Str and Sig Qual: the percentages, with the dBm and dB (when
// the tuner gives them) in the tooltips
void CollectorWindow::show_signal_cells(int channel, int strength, int quality, const QString &raw)
{
    set_cell(channel, COL_STRENGTH, QString::number(strength), QColor(strength_color(strength)));
    set_cell(channel, COL_QUALITY, QString::number(quality), QColor(quality_color(quality)));
    int r;
    QTableWidget *t = table_for(channel, &r);
    if (!t) return;
    long dbm = raw_db(raw, "ss"), db = raw_db(raw, "snq");
    t->item(r, COL_STRENGTH)->setToolTip(dbm != -999 ? QString("Signal strength %1% (%2 dBm)").arg(strength).arg(dbm)
                                                     : QString("Signal strength %1%").arg(strength));
    t->item(r, COL_QUALITY)->setToolTip(db != -999 ? QString("Signal quality %1% (%2 dB)").arg(quality).arg(db)
                                                   : QString("Signal quality %1%").arg(quality));
}

// The Status line: text in a bar that fills while a capture runs
void CollectorWindow::show_status(const QString &text, int remaining)
{
    status_text = text;
    QString shown = text;
    shown.replace('%', "%%");   // QProgressBar formats it
    if (remaining >= 0) {
        int total = qMax(1, settings.duration_sec);
        status_bar_line->setRange(0, total);
        status_bar_line->setValue(qBound(0, total - remaining, total));
    } else {
        status_bar_line->setRange(0, 1);
        status_bar_line->setValue(0);
    }
    status_bar_line->setFormat(shown);
}

// ------------------------------------------------------------------ meters

void CollectorWindow::color_meter(QProgressBar *bar, const QString &color)
{
    if (bar->property("meter_color").toString() == color) return;   // only when it changes
    bar->setProperty("meter_color", color);
    bar->setStyleSheet(QString("QProgressBar { text-align: center; font-weight: bold; color: black;"
                               " border: 1px solid gray; border-radius: 3px; }"
                               " QProgressBar::chunk { background-color: %1; }").arg(color));
}

void CollectorWindow::set_meters(bool locked, int strength, int quality, int symbol, const QString &raw)
{
    strength_bar->setValue(qBound(0, strength, 100));
    quality_bar->setValue(qBound(0, quality, 100));
    // The dBm and dB figures, when the tuner gives them ("ss=80(-45 dBm)
    // snq=90(24 dB)"), as in the QUI; the dB keeps going when the bar is full
    long dbm = raw_db(raw, "ss"), db = raw_db(raw, "snq");
    strength_bar->setFormat(dbm != -999 ? QString("%p% (%1 dBm)").arg(dbm) : QString("%p%"));
    quality_bar->setFormat(db != -999 ? QString("%p% (%1 dB)").arg(db) : QString("%p%"));
    symbol_bar->setValue(qBound(0, symbol, 100));
    color_meter(strength_bar, locked ? strength_color(strength) : kGrey);
    color_meter(quality_bar, locked ? quality_color(quality) : kGrey);
    color_meter(symbol_bar, locked ? (symbol >= 100 ? kGreen : kRed) : kGrey);
}

// ------------------------------------------------------------------ settings

void CollectorWindow::open_settings()
{
    SettingsDialog dlg(settings, this);
    if (dlg.exec() != QDialog::Accepted) return;
    QString old_channels = settings.channels;
    settings = dlg.result();
    settings.save();
    if (settings.channels != old_channels) rebuild_channel_tables();
}

// ------------------------------------------------------------------ rows

void ActiveRowDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    bool active = index.row() == active_row;
    bool selected = option.state & QStyle::State_Selected;
    if (!active && !selected) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);
    opt.state &= ~QStyle::State_Selected;
    opt.features &= ~QStyleOptionViewItem::Alternate;
    QVariant bg = index.data(Qt::BackgroundRole);   // keep the signal colours
    QColor row_color = active ? (selected ? kActiveSelectedColor : kActiveColor) : kSelectedColor;
    opt.backgroundBrush = bg.isValid() ? bg.value<QBrush>() : QBrush(row_color);
    opt.font.setBold(active);
    opt.palette.setColor(QPalette::Text, Qt::black);
    const QWidget *w = opt.widget;
    (w ? w->style() : QApplication::style())->drawControl(QStyle::CE_ItemViewItem, &opt, painter, w);
}

void CollectorWindow::set_active_channel(int channel)
{
    active_channel = channel;
    left_delegate->active_row = right_delegate->active_row = -1;
    int row = 0;
    if (QTableWidget *t = channel ? table_for(channel, &row) : nullptr) {
        (t == left_table ? left_delegate : right_delegate)->active_row = row;
        t->scrollToItem(t->item(row, 0));
    }
    left_table->viewport()->update();
    right_table->viewport()->update();
}

void CollectorWindow::set_status_cell(int channel, const QString &text, const QString &tooltip,
                                      const QColor &background)
{
    set_cell(channel, COL_STATUS, text, background);
    int row = 0;
    if (QTableWidget *t = table_for(channel, &row)) t->item(row, COL_STATUS)->setToolTip(tooltip);
}

void CollectorWindow::select_channel(int channel, bool selected)
{
    int row = 0;
    QTableWidget *t = table_for(channel, &row);
    if (!t) return;
    QModelIndex idx = t->model()->index(row, 0);
    t->selectionModel()->select(idx, (selected ? QItemSelectionModel::Select : QItemSelectionModel::Deselect)
                                     | QItemSelectionModel::Rows);
}

// A click selects or unselects (the table does that); when not scanning it
// also tunes there, so the meters (and that row) show that channel.
void CollectorWindow::channel_clicked(QTableWidget *table, int row)
{
    if (scanning || !current_tuner()) return;
    int left_count = (channels.size() + 1) / 2;
    int i = (table == left_table) ? row : left_count + row;
    if (i < 0 || i >= channels.size()) return;
    meter_channel(channels[i]);
}

// Arrow keys: 0 up, 1 down, 2 left, 3 right. Starts at the first channel
// when nothing is metered; stops at the ends.
void CollectorWindow::step_metering(int kind)
{
    if (scanning || !current_tuner() || channels.isEmpty()) return;
    int i = channels.indexOf(metering_channel);
    int left_count = (channels.size() + 1) / 2;
    int target;
    if (i < 0) target = 0;
    else if (kind == 0) target = i - 1;
    else if (kind == 1) target = i + 1;
    else if (kind == 2) target = i >= left_count ? i - left_count : i;
    else target = i < left_count ? qMin(i + left_count, channels.size() - 1) : i;
    if (target < 0 || target >= channels.size() || (i >= 0 && target == i)) return;
    meter_channel(channels[target]);
    int r;
    if (QTableWidget *t = table_for(channels[target], &r)) t->scrollToItem(t->item(r, 0));
}

void CollectorWindow::meter_channel(int channel)
{
    metering_channel = channel;
    poll_timer->start();
    update_stop_button();
    set_active_channel(metering_channel);
    tune(spec_for(metering_channel));
    channel_label->setText(QString("%1 (tuning)").arg(metering_channel));
    show_status(QString("Metering channel %1").arg(metering_channel));
    set_meters(false, 0, 0, 0);
}

// Space: select or unselect the metered channel (the one the arrow keys
// move), to add it to the next scan. Not while scanning.
void CollectorWindow::toggle_metered_selection()
{
    if (scanning || !metering_channel) return;
    int r;
    QTableWidget *t = table_for(metering_channel, &r);
    if (!t) return;
    select_channel(metering_channel, !t->selectionModel()->isRowSelected(r, QModelIndex()));
}

// ------------------------------------------------------------------ the scan

void CollectorWindow::set_scan_ui(bool running)
{
    scanning = running;
    tuner_box->setEnabled(!running && tuners.size() > 1);
    refresh_button->setEnabled(!running);
    settings_button->setEnabled(!running);
    poll_timer->setInterval(500);
    if (running) poll_timer->start();
    update_scan_button();
    update_stop_button();
}

void CollectorWindow::start_pat_scan()
{
    const TunerEntry *t = current_tuner();
    if (scanning || selected_channels().isEmpty() || !t) return;
    pat_scan = true;
    pat_done.clear();
    load_tsid_calls();
    done_count = saved_count = nolock_count = failed_count = 0;
    metering_channel = 0;
    set_scan_ui(true);   // the Progress bar is for capture scans
    next_channel();
}

void CollectorWindow::start_scan()
{
    if (scanning || selected_channels().isEmpty() || !current_tuner()) return;
    pat_scan = false;
    load_tsid_calls();
    done_count = saved_count = nolock_count = failed_count = 0;
    metering_channel = 0;
    scan_progress->setFormat("%v of %m channels");
    set_scan_ui(true);
    next_channel();
}

// The lowest selected channel: finished ones are unselected, and channels
// selected during the scan are picked up in channel order.
void CollectorWindow::next_channel()
{
    if (!scanning) return;
    QVector<int> todo = selected_channels();
    // A PAT scan leaves the selection alone (so a capture scan can follow),
    // so it skips the channels it has done
    if (pat_scan) todo.erase(std::remove_if(todo.begin(), todo.end(), [this](int c) { return pat_done.contains(c); }), todo.end());
    if (!pat_scan) {
        scan_progress->setRange(0, qMax(1, done_count + todo.size()));
        scan_progress->setValue(done_count);
    }
    if (todo.isEmpty()) {
        if (pat_scan)
            finish_scan(QString("PAT scan complete: %1 found, %2 no lock, %3 no info.")
                        .arg(saved_count).arg(nolock_count).arg(failed_count));
        else
            finish_scan(QString("Scan complete: %1 saved, %2 no lock, %3 failed.")
                        .arg(saved_count).arg(nolock_count).arg(failed_count));
        return;
    }
    scan_channel = todo.first();
    plps.clear();
    all_plps.clear();
    plp16_dropped = false;
    plp_freq.clear();
    ready_count = 0;
    set_active_channel(scan_channel);
    for (int c : { COL_STRENGTH, COL_QUALITY, COL_TSID, COL_CALL, COL_PROGRAMS }) set_cell(scan_channel, c, QString());
    for (int c : { COL_STRENGTH, COL_QUALITY, COL_TSID, COL_PROGRAMS }) { int r; if (QTableWidget *t = table_for(scan_channel, &r)) t->item(r, c)->setToolTip(QString()); }
    set_status_cell(scan_channel, "Tuning");
    show_status(QString("Tuning channel %1...").arg(scan_channel));
    scan_spec = spec_for(scan_channel);
    tune(scan_spec);
    tuned_at_ms = QDateTime::currentMSecsSinceEpoch();
    state = WAIT_LOCK;
}

// Locked. ATSC 3.0: ask for the PLPs to capture, and see that they stay
// locked together before starting. ATSC 1.0: start.
void CollectorWindow::begin_capture(const TunerSnapshot &snap)
{
    scan_atsc3 = QString(snap.status.lock_str).contains("atsc3");
    if (!scan_atsc3) {
        plps.clear();
        start_session();
        return;
    }
    plp_freq = QString(snap.status.channel).section(':', 1, 1);
    if (settings.plp_mode == CollectorSettings::PLPS_DECODING || plp_freq.isEmpty()) {
        plps.clear();          // the tuner's choice; still check that it holds
        start_plp_check();
        return;
    }
    // Every PLP in the list; a tuner decodes at most 4 at once
    QList<int> all;
    static const QRegularExpression plp_line("^\\s*(\\d+):");
    for (const QString &line : snap.plpinfo.split('\n')) {
        QRegularExpressionMatch m = plp_line.match(line);
        if (m.hasMatch()) all.append(m.captured(1).toInt());
    }
    std::sort(all.begin(), all.end());
    all_plps = all;
    plps = all.mid(0, 4);
    if (plps.isEmpty()) {
        start_plp_check();
        return;
    }
    QStringList ids;
    for (int p : plps) ids << QString::number(p);
    scan_spec = QString("atsc3:%1:%2").arg(plp_freq, ids.join('+'));
    tune(scan_spec);
    start_plp_check();
}

// Some PLP combinations never lock together: the tuner locks them, drops
// them, locks them again, a couple of times a second. So the signal must
// stay locked, with full symbol quality and the PLPs asked for decoding, for
// 2 s in a row, watched every 200 ms; three drops, or 6 s without that, and
// they won't. PLP 16 isn't waited for: it's a very low bitrate (and robust)
// PLP that can take a while to show as locked, so as long as the rest hold
// steady, the capture starts with it included.
void CollectorWindow::start_plp_check()
{
    QStringList ids;
    for (int p : plps) ids << QString::number(p);
    QString what = ids.isEmpty() ? QString("the signal") : QString("PLP%1 %2").arg(ids.size() > 1 ? "s" : "", ids.join(", "));
    set_status_cell(scan_channel, ids.isEmpty() ? QString("Checking lock") : QString("Locking PLPs %1").arg(ids.join(", ")));
    show_status(QString("Channel %1: waiting for %2 to stay locked...").arg(scan_channel).arg(what));
    plp_check_started_ms = QDateTime::currentMSecsSinceEpoch();
    stable_since_ms = 0;
    flaps = 0;
    state = WAIT_PLPS;
    poll_timer->setInterval(200);
}

void CollectorWindow::check_plps(const TunerSnapshot &snap)
{
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool ok = snap.ok && QString(snap.status.lock_str).contains("atsc3") && snap.status.symbol_error_quality >= 100;
    if (ok) {
        QList<int> locked = locked_plps(snap.plpinfo);
        QList<int> required = plps;
        if (required.size() > 1) required.removeAll(16);   // see above
        if (plps.isEmpty()) ok = !locked.isEmpty();   // the tuner's choice: any PLP
        for (int p : required) if (!locked.contains(p)) ok = false;
    }
    if (ok) {
        if (!stable_since_ms) stable_since_ms = now;
        if (now - stable_since_ms >= 2000) {
            poll_timer->setInterval(500);
            start_session();
        }
        return;
    }
    if (stable_since_ms) flaps++;   // it was all locked, and now isn't
    stable_since_ms = 0;
    if (flaps >= 3) plps_wont_lock(QString("lock comes and goes (dropped %1 times)").arg(flaps));
    else if (now - plp_check_started_ms > 6000) plps_wont_lock("didn't stay locked for 2 s");
}

// Pink for a channel that didn't come out whole: a PLP that wasn't saved,
// PLPs that wouldn't lock, or a capture that gave up
const QColor CollectorWindow::problem_pink(245, 178, 188);

// The PLPs asked for won't lock together. With the PLP 16 setting, try
// once more without PLP 16; otherwise the channel fails and the scan moves on.
void CollectorWindow::plps_wont_lock(const QString &why)
{
    poll_timer->setInterval(500);
    QStringList ids;
    for (int p : plps) ids << QString::number(p);
    if (settings.plp_mode == CollectorSettings::PLPS_ALL_DROP16 && plps.contains(16)
        && !plp16_dropped && plps.size() > 1) {
        plp16_dropped = true;
        plps.removeAll(16);
        QStringList rest;
        for (int p : plps) rest << QString::number(p);
        statusBar()->showMessage(QString("Channel %1: PLPs %2 %3; trying without PLP 16.").arg(scan_channel).arg(ids.join(", "), why));
        scan_spec = QString("atsc3:%1:%2").arg(plp_freq, rest.join('+'));
        tune(scan_spec);
        start_plp_check();
        set_status_cell(scan_channel, QString("Retrying without PLP 16"), why);
        return;
    }
    failed_count++;
    QString status = ids.isEmpty()   ? QString("Won't stay locked")
                   : ids.size() == 1 ? QString("PLP %1 won't stay locked").arg(ids.first())
                                     : QString("PLPs %1 won't lock together").arg(ids.join(", "));
    channel_done(status, why, problem_pink);
}

void CollectorWindow::start_session()
{
    const TunerEntry *e = current_tuner();
    if (!e) return;

    CaptureRequest req;
    req.device_ip = e->usb ? QString() : e->ip;
    req.device_id = e->name;
    req.tuner = e->tuner;
    req.save_directory = settings.save_directory;
    req.duration_sec = settings.duration_sec;
    req.restart_on_error = settings.restart_on_error;
    req.max_attempts = settings.restart_on_error ? settings.max_attempts : 0;
    // What we tuned and saw lock -- not one status reading, which on a
    // signal that comes and goes can catch it unlocked (or as the wrong standard)
    req.original_channel = scan_spec;
    req.atsc3 = scan_atsc3;
    req.channel_map = ChannelMap(channel_map_name);
    req.plps = plps;
    req.wait_for_plps = false;   // check_plps() has seen them hold (PLP 16 excepted)
    if (e->usb) {
        req.usb_adapter = e->tuner;
        req.usb_kind = e->usb_kind;
        req.usb_host = poller;
        req.atsc3_format = "alp-pcap";
    } else {
        // PCAP needs a model that reports dBm, as in the QUI
        QByteArray raw = last_raw_status.toUtf8();
        req.atsc3_format = status_has_dbm(raw.constData()) ? settings.atsc3_format : QString("dbg");
    }

    capture = new CaptureSession(req, this);
    connect(capture, &CaptureSession::status_message, this, [this](const QString &msg) {
        // "Error detected (3 sequence errors). Restarting capture (attempt 2)..."
        // is too long for the Status line: "Attempt 2: 3 sequence errors" there,
        // the whole message in the window's status bar and the row's tooltip
        static const QRegularExpression err("^Error detected \\((.*)\\)\\. Restarting capture \\(attempt (\\d+)\\)");
        QRegularExpressionMatch m = err.match(msg);
        if (m.hasMatch()) {
            show_status(QString("Attempt %1: %2").arg(m.captured(2), m.captured(1)));
            statusBar()->showMessage(QString("Channel %1: %2").arg(scan_channel).arg(msg));
        } else {
            show_status(msg);
        }
        if (msg.startsWith("Restarting") || msg.startsWith("Error detected"))
            set_status_cell(scan_channel, "Restarting (errors)", msg);
        else if (msg.startsWith("Waiting for all PLPs") || msg.startsWith("No locked PLPs"))
            set_status_cell(scan_channel, "Waiting for PLPs", msg);
    });
    connect(capture, &CaptureSession::countdown, this, [this](int seconds) {
        if (seconds < 0 || !capture) return;
        QString t = QString("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
        set_status_cell(scan_channel, QString("Capturing %1").arg(t), capture->filename());
        show_status(QString("Capturing ATSC %1 - %2 remaining").arg(capture->is_atsc3() ? "3.0" : "1.0", t), seconds);
    });
    connect(capture, &CaptureSession::finished, this, &CollectorWindow::handle_capture_finished);
    connect(capture, &CaptureSession::alert, this, [this](const QString &text, bool) {
        statusBar()->showMessage(text);   // no dialogs in the middle of a run
    });
    state = CAPTURING;
    // An ATSC 3.0 capture judges every status reading for drops: read more often
    poll_timer->setInterval(req.atsc3 && !e->usb ? 250 : 500);
    set_status_cell(scan_channel, "Starting capture");
    capture->start();
}

void CollectorWindow::handle_capture_finished(CaptureSession::Outcome outcome, const QString &message)
{
    CaptureSession *c = capture;
    capture = nullptr;
    bool atsc3 = c && c->is_atsc3();
    if (c) c->deleteLater();

    if (outcome == CaptureSession::Stopped) {
        set_status_cell(scan_channel, "Stopped", message);   // stays selected for next time
        return;
    }

    QStringList ids;
    for (int p : plps) ids << QString::number(p);

    // Still possible: the capture's own last check of the PLPs
    if (outcome == CaptureSession::Failed && message.startsWith("Could not lock all requested PLPs") && scanning) {
        plps_wont_lock("not all locked when the capture started");
        return;
    }

    if (outcome == CaptureSession::Completed) {
        saved_count++;
        if (atsc3) {
            QString which = ids.isEmpty() ? QString() : QString(": PLP%1 %2").arg(ids.size() > 1 ? "s" : "", ids.join(", "));
            // PLPs the channel has that aren't in the capture (PLP 16 left
            // out, or more than 4): say which, and mark the row pink
            QStringList missing;
            for (int p : all_plps) if (!plps.contains(p)) missing << QString::number(p);
            QString tip = message;
            QColor bg;
            if (!missing.isEmpty() && !plps.isEmpty()) {
                which += QString(" (not %1)").arg(missing.join(", "));
                tip = QString("Not saved: PLP%1 %2%3.\n%4").arg(missing.size() > 1 ? "s" : "", missing.join(", "),
                          plp16_dropped ? " (wouldn't lock together with the others)" : "", message);
                bg = problem_pink;
            }
            channel_done("Saved" + which, tip, bg);
        } else {
            channel_done("Saved", message);
        }
        return;
    }

    failed_count++;
    if (message.startsWith("Gave up"))
        channel_done(QString("Gave up: errors (%1 tries)").arg(settings.max_attempts), message, problem_pink);
    else if (message.startsWith("No locked PLPs"))
        channel_done("No PLPs locked", message, problem_pink);
    else
        channel_done("Failed", message);
}

// The current channel is finished: unselect it and go on to the next
void CollectorWindow::channel_done(const QString &status, const QString &tooltip, const QColor &background)
{
    poll_timer->setInterval(500);
    set_status_cell(scan_channel, status, tooltip, background);
    if (pat_scan) pat_done.insert(scan_channel);
    else select_channel(scan_channel, false);
    done_count++;
    state = IDLE;
    QTimer::singleShot(200, this, &CollectorWindow::next_channel);
}

void CollectorWindow::finish_scan(const QString &message)
{
    state = IDLE;
    // The tuner stays on the last channel, so that row stays active and
    // metered, as if it had been clicked
    metering_channel = scan_channel;
    set_scan_ui(false);
    set_active_channel(metering_channel);
    show_status(message);
    statusBar()->showMessage(message);
    update_stop_button();
}

// Stop (button or Esc): stops a scan, or else the metering
void CollectorWindow::stop_pressed()
{
    if (scanning) stop_scan();
    else stop_metering();
}

void CollectorWindow::stop_metering()
{
    if (scanning || !metering_channel) return;
    metering_channel = 0;
    poll_timer->stop();
    set_active_channel(0);
    set_meters(false, 0, 0, 0);
    channel_label->setText("-");
    show_status("Metering stopped.");
    update_stop_button();
}

void CollectorWindow::update_stop_button()
{
    stop_button->setEnabled(scanning || metering_channel);
    stop_button->setToolTip(scanning ? "Stop the scan (Esc)" : "Stop metering (Esc)");
}

void CollectorWindow::stop_scan()
{
    if (!scanning) return;
    scanning = false;   // first, so nothing moves on to the next channel
    if (capture) capture->stop();   // reports back through handle_capture_finished
    else if (scan_channel) set_status_cell(scan_channel, "Stopped");
    finish_scan("Scan stopped.");
}

// ------------------------------------------------------------------ stream info

// PAT scan, locked: wait for the stream info to have a TSID and stop
// changing for 2 s (the programs and names arrive over a few seconds), or
// give up after 10 s with what there is.
void CollectorWindow::check_info(const TunerSnapshot &snap)
{
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    QString info = snap.streaminfo.trimmed();
    bool has_tsid = info.contains("tsid=");
    if (info != last_info) {
        last_info = info;
        info_stable_since_ms = now;
    }
    bool settled = has_tsid && now - info_stable_since_ms >= 2000;
    bool timed_out = now - info_started_ms >= 10000;
    if (!settled && !timed_out) return;

    bool atsc3 = QString(snap.status.lock_str).contains("atsc3");
    if (has_tsid) {
        saved_count++;
        channel_done(atsc3 ? "Found (ATSC 3.0)" : "Found (ATSC 1.0)", info);
    } else {
        failed_count++;
        channel_done(info.isEmpty() ? "Locked, no stream info" : "Locked, no TSID", info);
    }
}

// The HDHomeRun's stream info, for the row:
//   tsid=0x0817
//   3: 8.1 WRIC-HD
//   4: 8.2 Bounce (encrypted)
// or "program=3 vchannel=8.1 name=WRIC-HD" from some firmware. TSID in
// decimal (hex in the tooltip); Call comes from tsid_calls.conf, by TSID;
// Programs is how many there are, with the list in the tooltip.
void CollectorWindow::show_stream_info(int channel, const QString &streaminfo, bool atsc3)
{
    QByteArray b = streaminfo.toUtf8();
    long tsid = parse_status_value(b.constData(), "tsid=");
    QStringList lines;   // the programs
    for (const QString &raw : streaminfo.split('\n')) {
        QString line = raw.trimmed();
        if (!program_number_from_line(line).isEmpty()) lines << line;
    }
    if (tsid != -999) {
        set_cell(channel, COL_TSID, QString::number(tsid));
        int r;
        if (QTableWidget *t = table_for(channel, &r))
            t->item(r, COL_TSID)->setToolTip(QString("%1 (0x%2)").arg(tsid).arg(tsid, 4, 16, QChar('0')));
    }
    // Call: from tsid_calls.conf; blank when it has no entry for this TSID.
    // A station's ATSC 3.0 BSID is meant to be its 1.0 TSID minus one, so
    // for 3.0 try BSID + 1 first, then the BSID itself.
    if (tsid != -999) {
        QString call;
        if (atsc3 && tsid < 0xFFFF) call = tsid_calls.call(tsid + 1, channel);
        if (call.isEmpty()) call = tsid_calls.call(tsid, channel);
        set_cell(channel, COL_CALL, call);
    }
    if (!lines.isEmpty()) {
        set_cell(channel, COL_PROGRAMS, QString::number(lines.size()));
        int r;
        if (QTableWidget *t = table_for(channel, &r)) t->item(r, COL_PROGRAMS)->setToolTip(lines.join('\n'));
    }
}

// tsid_calls.conf, read again at each scan so edits are picked up
void CollectorWindow::load_tsid_calls()
{
    if (!tsid_calls.load()) return;
    for (const QString &p : tsid_calls.problems) qWarning().noquote() << p;
}

// ------------------------------------------------------------------ standards

QString CollectorWindow::spec_for(int channel) const
{
    switch (forced_standard.value(channel, STD_AUTO)) {
    case STD_ATSC1: return QString("8vsb:%1").arg(channel);
    case STD_ATSC3: return QString("atsc3:%1").arg(channel);   // PLP 0 until the PLP list is read
    default:        return QString("auto:%1").arg(channel);
    }
}

// A forced standard shows on the RF Ch cell: green for ATSC 3.0, lavender
// for ATSC 1.0; Auto leaves it plain
const QColor CollectorWindow::atsc3_green(170, 225, 170);
const QColor CollectorWindow::atsc1_lavender(212, 204, 240);

void CollectorWindow::show_standard(int channel)
{
    int r;
    QTableWidget *t = table_for(channel, &r);
    if (!t) return;
    QTableWidgetItem *it = t->item(r, COL_CHANNEL);
    switch (forced_standard.value(channel, STD_AUTO)) {
    case STD_ATSC3:
        it->setBackground(atsc3_green);
        it->setForeground(QColor(Qt::black));
        it->setToolTip("Tuned as ATSC 3.0 (right-click to change)");
        break;
    case STD_ATSC1:
        it->setBackground(atsc1_lavender);
        it->setForeground(QColor(Qt::black));
        it->setToolTip("Tuned as ATSC 1.0 (right-click to change)");
        break;
    default:
        it->setData(Qt::BackgroundRole, QVariant());
        it->setData(Qt::ForegroundRole, QVariant());
        it->setToolTip("Tuned as ATSC 1.0 or 3.0, whichever is found (right-click to choose)");
    }
}

// Right-click on a row: its standard. On a selected row, it applies to all
// the selected rows. A scan uses it from the next channel it tunes.
void CollectorWindow::channel_menu(QTableWidget *table, const QPoint &pos)
{
    QTableWidgetItem *at = table->itemAt(pos);
    if (!at) return;
    int left_count = (channels.size() + 1) / 2;
    int i = (table == left_table) ? at->row() : left_count + at->row();
    if (i < 0 || i >= channels.size()) return;
    QVector<int> targets;
    if (table->selectionModel()->isRowSelected(at->row(), QModelIndex())) targets = selected_channels();
    if (targets.isEmpty() || !targets.contains(channels[i])) targets = { channels[i] };

    int current = forced_standard.value(channels[i], STD_AUTO);
    QMenu menu(this);
    menu.addSection(targets.size() == 1 ? QString("Channel %1").arg(targets.first())
                                        : QString("%1 selected channels").arg(targets.size()));
    QActionGroup group(&menu);
    struct { int std; const char *text; } choices[] = {
        { STD_AUTO, "Auto (1.0 or 3.0)" }, { STD_ATSC1, "ATSC 1.0" }, { STD_ATSC3, "ATSC 3.0" } };
    for (auto &c : choices) {
        QAction *a = menu.addAction(c.text);
        a->setCheckable(true);
        a->setChecked(c.std == current);
        a->setData(c.std);
        group.addAction(a);
    }
    QAction *picked = menu.exec(table->viewport()->mapToGlobal(pos));
    if (!picked) return;
    int std = picked->data().toInt();
    for (int ch : targets) {
        if (std == STD_AUTO) forced_standard.remove(ch);
        else forced_standard.insert(ch, std);
        show_standard(ch);
    }
    // The metered channel is retuned at once to match
    if (!scanning && metering_channel && targets.contains(metering_channel)) meter_channel(metering_channel);
}
