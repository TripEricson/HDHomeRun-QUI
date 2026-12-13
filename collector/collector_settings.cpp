/*
 * collector_settings.cpp
 *
 * QUI Collector's settings, and the dialog that edits them.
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

#include "collector_settings.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <algorithm>

static const char *kOrg = "HDHomeRunQUI";
static const char *kApp = "QUICollector";

void CollectorSettings::load()
{
    QSettings st(kOrg, kApp);
    // Start in the QUI's save folder, if it has one
    QString default_dir = QSettings(kOrg, "Config").value("save_directory").toString();
    if (default_dir.isEmpty()) default_dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);

    duration_sec = st.value("duration_sec", duration_sec).toInt();
    save_directory = st.value("save_directory", default_dir).toString();
    channels = st.value("channels", channels).toString();
    atsc3_format = st.value("atsc3_format", atsc3_format).toString();
    plp_mode = qBound(0, st.value("plp_mode", plp_mode).toInt(), 2);
    restart_on_error = st.value("restart_on_error", restart_on_error).toBool();
    max_attempts = st.value("max_attempts", max_attempts).toInt();
    lock_timeout_sec = st.value("lock_timeout_sec", lock_timeout_sec).toInt();
    if (parse_channels(channels).isEmpty()) channels = "2-36";
}

void CollectorSettings::save() const
{
    QSettings st(kOrg, kApp);
    st.setValue("duration_sec", duration_sec);
    st.setValue("save_directory", save_directory);
    st.setValue("channels", channels);
    st.setValue("atsc3_format", atsc3_format);
    st.setValue("plp_mode", plp_mode);
    st.setValue("restart_on_error", restart_on_error);
    st.setValue("max_attempts", max_attempts);
    st.setValue("lock_timeout_sec", lock_timeout_sec);
}

QVector<int> CollectorSettings::parse_channels(const QString &spec)
{
    QSet<int> set;
    QString text = spec;
    text.remove(' ');
    if (text.isEmpty()) return {};
    for (const QString &part : text.split(',')) {
        QStringList ends = part.split('-');
        if (ends.size() > 2) return {};
        bool ok1 = false, ok2 = false;
        int lo = ends[0].toInt(&ok1);
        int hi = ends.size() == 2 ? ends[1].toInt(&ok2) : lo;
        if (ends.size() == 1) ok2 = ok1;
        if (!ok1 || !ok2 || lo < 1 || hi > 158 || lo > hi) return {};
        for (int c = lo; c <= hi; c++) set.insert(c);
    }
    QVector<int> list(set.begin(), set.end());
    std::sort(list.begin(), list.end());
    return list;
}

// ------------------------------------------------------------------ dialog

SettingsDialog::SettingsDialog(const CollectorSettings &settings, QWidget *parent)
    : QDialog(parent), s(settings)
{
    setWindowTitle("QUI Collector Settings");

    duration = new QSpinBox(this);
    duration->setRange(1, 86400);
    duration->setSuffix(" s");
    duration->setValue(s.duration_sec);

    folder = new QLineEdit(s.save_directory, this);
    QPushButton *browse = new QPushButton("Browse...", this);
    connect(browse, &QPushButton::clicked, this, [this]() {
        QString d = QFileDialog::getExistingDirectory(this, "Save Captures To", folder->text());
        if (!d.isEmpty()) folder->setText(d);
    });
    QHBoxLayout *folder_row = new QHBoxLayout;
    folder_row->addWidget(folder, 1);
    folder_row->addWidget(browse);

    channels = new QLineEdit(s.channels, this);
    channels->setPlaceholderText("2-36");
    channels->setToolTip("RF channels to list: ranges and single channels separated by commas,\n"
                         "e.g. 2-36 (US since the repack), 2-36,38-51 or 14-36");
    channels_note = new QLabel(this);
    channels_note->setStyleSheet("color: gray;");
    auto update_note = [this]() {
        QVector<int> list = CollectorSettings::parse_channels(channels->text());
        channels_note->setText(list.isEmpty() ? QString("Not a channel list (e.g. 2-36 or 2-36,38-51)")
                                              : QString("%1 channels").arg(list.size()));
    };
    connect(channels, &QLineEdit::textChanged, this, update_note);
    update_note();

    format = new QComboBox(this);
    format->addItem("ALP PCAP (.pcap)", "alp-pcap");
    format->addItem("Debug (.dbg)", "dbg");
    format->addItem("IPv4 PCAP (.pcap)", "ipv4-pcap");
    format->setCurrentIndex(qMax(0, format->findData(s.atsc3_format)));
    format->setToolTip("PCAP formats need an HDHomeRun model that reports dBm; others save .dbg.\n"
                       "USB tuners always save ALP PCAP.");

    plps = new QComboBox(this);
    plps->addItem("All PLPs (up to 4)");
    plps->addItem("All PLPs; without PLP 16 if they won't lock together");
    plps->addItem("Only the PLPs the tuner picks (usually PLP 0)");
    plps->setCurrentIndex(s.plp_mode);
    plps->setToolTip("A tuner decodes at most 4 PLPs at once, and some combinations never\n"
                     "lock together. The second choice then tries again without PLP 16.");

    restart = new QCheckBox("Discard a capture with errors and start it again", this);
    restart->setChecked(s.restart_on_error);

    attempts = new QSpinBox(this);
    attempts->setRange(0, 99);
    attempts->setSpecialValueText("No limit");
    attempts->setValue(s.max_attempts);
    attempts->setToolTip("After this many tries the channel is marked and the scan moves on.\n"
                         "Without a limit, one weak channel can hold up the rest.");
    connect(restart, &QCheckBox::toggled, attempts, &QWidget::setEnabled);
    attempts->setEnabled(s.restart_on_error);

    lock_timeout = new QSpinBox(this);
    lock_timeout->setRange(1, 60);
    lock_timeout->setSuffix(" s");
    lock_timeout->setValue(s.lock_timeout_sec);

    QFormLayout *form = new QFormLayout;
    form->addRow("Capture length:", duration);
    form->addRow("Save captures to:", folder_row);
    form->addRow("Channels:", channels);
    form->addRow("", channels_note);
    form->addRow("ATSC 3.0 capture:", format);
    form->addRow("ATSC 3.0 PLPs:", plps);
    form->addRow("Restart on error:", restart);
    form->addRow("Tries per channel:", attempts);
    form->addRow("Wait for lock:", lock_timeout);

    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(buttons);
    resize(520, sizeHint().height());
}

void SettingsDialog::accept()
{
    if (CollectorSettings::parse_channels(channels->text()).isEmpty()) {
        QMessageBox::warning(this, "Settings", "Enter the channels as ranges and single channels\n"
                                               "separated by commas, e.g. 2-36 or 2-36,38-51.");
        channels->setFocus();
        return;
    }
    if (folder->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, "Settings", "Choose a folder for the captures.");
        return;
    }
    s.duration_sec = duration->value();
    s.save_directory = folder->text().trimmed();
    s.channels = channels->text().remove(' ');
    s.atsc3_format = format->currentData().toString();
    s.plp_mode = plps->currentIndex();
    s.restart_on_error = restart->isChecked();
    s.max_attempts = attempts->value();
    s.lock_timeout_sec = lock_timeout->value();
    QDialog::accept();
}

CollectorSettings SettingsDialog::result() const
{
    return s;
}
