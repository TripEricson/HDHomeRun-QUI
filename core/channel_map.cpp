/*
 * channel_map.cpp
 *
 * A channel map from libhdhomerun's tables.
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

#include "channel_map.h"
#include <QDebug>
#include <QMap>
#include <climits>
#include <cstdlib>

void ChannelMap::load(const QString &map_name)
{
    map = map_name;

    // libhdhomerun orders entries by frequency; we sort by channel number,
    // since that's how a channel spinner and seek step.
    QMap<int, long> by_number;
    struct hdhomerun_channel_list_t *list = hdhomerun_channel_list_create(map_name.toUtf8().constData());
    if (list) {
        for (struct hdhomerun_channel_entry_t *e = hdhomerun_channel_list_first(list); e;
             e = hdhomerun_channel_list_next(list, e)) {
            by_number.insert(hdhomerun_channel_entry_channel_number(e), (long)hdhomerun_channel_entry_frequency(e));
        }
        hdhomerun_channel_list_destroy(list);
    }

    // US broadcast TV ends at 36 since the repack; libhdhomerun's us-bcast
    // table still lists 38-51 from before it.
    const int last_channel = (map_name == "us-bcast") ? 36 : INT_MAX;

    channel_numbers.clear();
    channel_freqs.clear();
    for (auto it = by_number.cbegin(); it != by_number.cend(); ++it) {
        if (it.key() > last_channel) break;   // QMap iterates in channel order
        channel_numbers.append(it.key());
        channel_freqs.append(it.value());
    }
    if (channel_numbers.isEmpty()) {
        qDebug() << "No channel list for channel map" << map_name;
    }
}

int ChannelMap::frequency_to_channel(long freq) const
{
    int best = -1;
    long best_diff = 3000000;
    for (int i = 0; i < channel_freqs.size(); i++) {
        long diff = labs(channel_freqs[i] - freq);
        if (diff < best_diff) { best_diff = diff; best = channel_numbers[i]; }
    }
    return best;
}

long ChannelMap::channel_to_frequency(int channel) const
{
    int i = channel_numbers.indexOf(channel);
    return i >= 0 ? channel_freqs[i] : 0;
}

int ChannelMap::next_channel(int from, int direction, bool wrap) const
{
    if (channel_numbers.isEmpty()) return -1;
    if (direction > 0) {
        for (int n : channel_numbers) if (n > from) return n;
        return wrap ? channel_numbers.first() : -1;
    }
    for (int i = channel_numbers.size() - 1; i >= 0; i--) {
        if (channel_numbers[i] < from) return channel_numbers[i];
    }
    return wrap ? channel_numbers.last() : -1;
}

QStringList ChannelMap::supported_maps(struct hdhomerun_device_t *dev)
{
    QStringList maps;
    if (dev) {
        char *val = NULL;
        if (hdhomerun_device_get_var(dev, "/sys/features", &val, NULL) > 0 && val) {
            for (const QString &line : QString::fromUtf8(val).split('\n')) {
                if (line.startsWith("channelmap:")) {
                    maps = line.mid(11).split(' ', Qt::SkipEmptyParts);
                    break;
                }
            }
        }
    }
    if (maps.isEmpty()) maps = QStringList{"us-bcast", "us-cable", "us-hrc", "us-irc"};
    return maps;
}
