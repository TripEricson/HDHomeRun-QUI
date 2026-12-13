/*
 * collector_settings.h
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

#ifndef COLLECTOR_SETTINGS_H
#define COLLECTOR_SETTINGS_H

#include <QDialog>
#include <QString>
#include <QVector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

struct CollectorSettings {
    int duration_sec = 30;            // length of each capture
    QString save_directory;           // where captures go
    QString channels = "2-36";        // RF channels to list, e.g. "2-36" or "2-36,38-51"
    QString atsc3_format = "alp-pcap";// "alp-pcap", "dbg" or "ipv4-pcap" (HDHomeRun); USB: ALP pcap
    // ATSC 3.0: which PLPs to capture
    enum PlpMode { PLPS_ALL = 0, PLPS_ALL_DROP16 = 1, PLPS_DECODING = 2 };
    int plp_mode = PLPS_ALL_DROP16;
    bool restart_on_error = true;     // discard a capture with errors and start it again
    int max_attempts = 5;             // ... at most this many times per channel (0 = no limit)
    int lock_timeout_sec = 5;         // how long to wait for a lock before "No Lock"

    void load();
    void save() const;

    // "2-36,38-51" -> sorted channel numbers; empty if the text isn't a
    // valid list (1-158, ranges low-high, separated by commas).
    static QVector<int> parse_channels(const QString &spec);
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(const CollectorSettings &settings, QWidget *parent = nullptr);
    CollectorSettings result() const;

protected:
    void accept() override;

private:
    CollectorSettings s;
    QSpinBox *duration;
    QLineEdit *folder;
    QLineEdit *channels;
    QLabel *channels_note;
    QComboBox *format;
    QComboBox *plps;
    QCheckBox *restart;
    QSpinBox *attempts;
    QSpinBox *lock_timeout;
};

#endif // COLLECTOR_SETTINGS_H
