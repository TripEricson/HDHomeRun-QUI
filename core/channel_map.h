/*
 * channel_map.h
 *
 * A channel map (us-bcast, us-cable, ...) from libhdhomerun's tables:
 * channel numbers in order, their centre frequencies, and lookups both ways.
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

#ifndef CHANNEL_MAP_H
#define CHANNEL_MAP_H

#include "hdhr_common.h"
#include <QString>
#include <QStringList>
#include <QVector>

class ChannelMap {
public:
    ChannelMap() = default;
    explicit ChannelMap(const QString &map_name) { load(map_name); }

    // Builds the list for a map from libhdhomerun's tables, so gaps (e.g.
    // broadcast 37) and cable channels above 69 are handled. Sorted by
    // channel number. us-bcast stops at 36 (the post-repack TV band).
    void load(const QString &map_name);

    const QString &name() const { return map; }
    const QVector<int> &numbers() const { return channel_numbers; }
    const QVector<long> &frequencies() const { return channel_freqs; }
    bool isEmpty() const { return channel_numbers.isEmpty(); }
    bool contains(int channel) const { return channel_numbers.contains(channel); }

    // Channel whose centre frequency is closest, less than 3 MHz away
    // (inside a 6 MHz channel; exactly 3 MHz is a band edge). -1 if none.
    int frequency_to_channel(long freq) const;
    // Centre frequency of a channel in this map; 0 if it isn't one.
    long channel_to_frequency(int channel) const;
    // Next channel above (direction > 0) or below (< 0) 'from'. With wrap,
    // runs off one end onto the other. -1 if there isn't one.
    int next_channel(int from, int direction, bool wrap) const;

    // The maps a device supports, from the "channelmap:" line of
    // /sys/features, as the TUI reads them. The four US maps if the device
    // doesn't say (or dev is null).
    static QStringList supported_maps(struct hdhomerun_device_t *dev);

private:
    QString map;
    QVector<int> channel_numbers;
    QVector<long> channel_freqs;   // centre frequency for each entry
};

#endif // CHANNEL_MAP_H
