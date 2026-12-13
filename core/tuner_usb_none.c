/*
 * tuner_usb_none.c
 *
 * Stand-ins for tuner_cxd28xx.c and tuner_dvb.c on systems other than
 * Linux: their drivers (and /dev/dvb, /dev/alpraw) exist only there. With
 * no discover function, tuner.c simply finds no USB tuners.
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

#include "tuner.h"

const struct tuner_backend tuner_backend_cxd28xx = {
    .name = "cxd28xx (Linux only)",
};

const struct tuner_backend tuner_backend_dvb = {
    .name = "linux-dvb (Linux only)",
};
