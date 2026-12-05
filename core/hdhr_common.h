/*
 * hdhr_common.h
 *
 * libhdhomerun include (with the Windows networking headers it needs) and
 * small helpers for reading and parsing what HDHomeRun tuners report.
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

#ifndef HDHR_COMMON_H
#define HDHR_COMMON_H

#ifdef _WIN32
// Windows: the networking headers must come before anything that might pull
// in <windows.h> (which would otherwise drag in the old winsock.h), and
// outside the extern "C" block below. CMake also defines WIN32_LEAN_AND_MEAN
// and NOMINMAX (so windows.h's min/max macros don't break qMin/std::min).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wspiapi.h>   // contains C++ templates; must not first appear inside extern "C"
#endif

extern "C" {
#include <hdhomerun.h>
}

#include <QString>

// Reads /tunerN/<name> by name with get_var (libhdhomerun's shortcut getters
// were getting error replies on the main connection). Returns an empty string
// if the device refuses, and logs the device's own error text.
QString read_tuner_var(struct hdhomerun_device_t *dev, int tuner, const char *name);

// The number after "key" in a status/debug string ("ss=", "tsid=", ...); -999 if absent.
long parse_status_value(const char *status_str, const char *key);
// The number in brackets after "key" ("ss=85(-62 dBm)" -> -62); -999 if absent.
long parse_db_value(const char *status_str, const char *key);
// Models that report signal levels in dBm ("ss=NN(-xx dBm)") -- the "tech"
// models, which also have /tunerN/l1detail.
bool status_has_dbm(const char *raw_status);

// Program number from one streaminfo line, matching the TUI's parser:
//   ATSC 1.0  "3: 4.1 WABC-HD"  or  "program 3: ..."   -> "3"
//   ATSC 3.0  "program=5001 vchannel=... plp=0"         -> "5001"
// Anything else (tsid=, bsid=, blank) -> empty.
QString program_number_from_line(const QString &line);

// This PC's address on the network that reaches device_ip (IPv4 where
// possible); empty if there's no route. Takes up to a second.
QString local_ip_toward(const QString &device_ip);

// A UDP port that's free right now; -1 if none.
int free_udp_port();

#endif // HDHR_COMMON_H
