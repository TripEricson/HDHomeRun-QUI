/*
 * tuner_dvb_conf.h
 *
 * Signal scaling for USB tuners on standard Linux DVB drivers (tuner_dvb.c),
 * from usb_tuners.conf: the same format as AtscInfo's tuner_devices.conf,
 * so its entries can be copied over. Each entry, found by USB vendor and
 * product ID, gives formulas that turn the driver's raw signal strength
 * ("ss") and SNR ("snr") into an HDHomeRun-like 0-100 scale.
 *
 * HDHomeRun TUI - Copyright (C) 2025 - Mark J. Colombo
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef TUNER_DVB_CONF_H
#define TUNER_DVB_CONF_H

#include <stdbool.h>

struct dvb_tuner_conf {
    char description[96];
    int vendor_id, product_id;
    char ss_scale[160];                // formula with "ss" ("" = none for Linux)
    char snr_scale[160];               // formula with "snr"
    bool force_v3;                     // read the old (version 3) values, not the v5 statistics
    bool ber_supported;                // read, but not used (see tuner_dvb.c)
    int open_delay_ms;                 // wait after opening the frontend
};

// The entry for a USB device, or NULL. Reads the files the first time:
// the built-in list, then usb_tuners.conf (its entries win), from
// $HDHR_USB_TUNERS_CONF, else $XDG_CONFIG_HOME/hdhr-tuners/usb_tuners.conf
// (~/.config/hdhr-tuners/usb_tuners.conf).
const struct dvb_tuner_conf *dvb_conf_find(int vendor_id, int product_id);

// Evaluates a formula with one variable (name = value): numbers, + - * /,
// brackets, and AtscInfo's min(a,b), max(a,b), minmax(v,lo,hi) and
// map(v,lo,hi,in,out) (in when lo <= v <= hi, else out). 0 on a bad formula.
int dvb_conf_eval(const char *formula, const char *name, double value, double *result);

// A formula's result as AtscInfo uses it: rounded, then kept within 0-100
int dvb_conf_scale(const char *formula, const char *name, double value, int *percent);

// Loads a conf file's text into the list (for tests). Returns entries added.
int dvb_conf_load_text(const char *text, const char *source);

#endif // TUNER_DVB_CONF_H
