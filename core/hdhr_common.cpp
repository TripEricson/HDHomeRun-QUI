/*
 * hdhr_common.cpp
 *
 * Small helpers for reading and parsing what HDHomeRun tuners report.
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

#include "hdhr_common.h"
#include <QDebug>
#include <QHostAddress>
#include <QUdpSocket>
#include <cstdio>
#include <cstdlib>
#include <cstring>

QString read_tuner_var(struct hdhomerun_device_t *dev, int tuner, const char *name)
{
    if (!dev) return QString();
    char path[48];
    snprintf(path, sizeof(path), "/tuner%d/%s", tuner, name);
    char *val = NULL;
    char *err = NULL;
    int r = hdhomerun_device_get_var(dev, path, &val, &err);
    if (r > 0 && val) return QString::fromUtf8(val);
    qDebug() << "get" << path << "failed (" << r << "):"
             << (err ? err : (r < 0 ? "communication error" : "no value"));
    return QString();
}

long parse_status_value(const char *status_str, const char *key)
{
    if (!status_str || !key) return -999;
    const char *found = strstr(status_str, key);
    if (found) return strtol(found + strlen(key), NULL, 0);
    return -999;
}

long parse_db_value(const char *status_str, const char *key)
{
    if (!status_str || !key) return -999;
    const char *key_found = strstr(status_str, key);
    if (key_found) {
        const char *paren_open = strchr(key_found, '(');
        if (paren_open) return strtol(paren_open + 1, NULL, 10);
    }
    return -999;
}

bool status_has_dbm(const char *raw)
{
    if (!raw) return false;
    const char *k = strstr(raw, "ss=");
    return k && strchr(k, '(') != NULL;
}

QString program_number_from_line(const QString &line)
{
    QString t = line.trimmed();
    if (t.startsWith("program=")) return t.mid(8).section(' ', 0, 0).trimmed();
    if (t.startsWith("program ")) return t.mid(8).section(' ', 0, 0).section(':', 0, 0).trimmed();
    if (!t.isEmpty() && t[0].isDigit() && t.contains(':')) return t.section(' ', 0, 0).section(':', 0, 0).trimmed();
    return QString();
}

QString local_ip_toward(const QString &device_ip)
{
    QUdpSocket socket;
    socket.connectToHost(QHostAddress(device_ip), 65001);
    if (socket.waitForConnected(1000)) {
        QHostAddress addr = socket.localAddress();
        if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
            bool success;
            quint32 ipv4_int = addr.toIPv4Address(&success);
            if (success) return QHostAddress(ipv4_int).toString();
        }
        return addr.toString();
    }
    return "";
}

int free_udp_port()
{
    QUdpSocket socket;
    // QHostAddress(...) spelled out: a bare enum is ambiguous between two bind() overloads in Qt 5
    if (socket.bind(QHostAddress(QHostAddress::AnyIPv4), 0)) {
        int port = socket.localPort();
        socket.close();
        return port;
    }
    return -1;
}
