/*
 * tuner_dvb.c
 *
 * Backend for ATSC 1.0 tuners on standard Linux DVB drivers -- Hauppauge,
 * AVerMedia, PCTV and the like, through /dev/dvb/adapterN -- for the
 * common tuner interface (tuner.h).
 *
 *   discovery        adapters whose frontend can do 8VSB, except the ones
 *                    the cxd28xx backend (tuner_cxd28xx.c) handles
 *   tuning           8VSB by RF channel (US plan, 2-69) or frequency;
 *                    "auto:" means 8VSB here
 *   status           lock from the frontend; strength and quality scaled
 *                    as AtscInfo does, per tuner, from usb_tuners.conf
 *                    (tuner_dvb_conf.c); symbol quality from the driver's
 *                    uncorrected-block count
 *   captures         MPEG-TS; the TS error counters are counted from the
 *                    stream, as for the cxd28xx
 *
 * Set HDHR_TUNER_DEBUG=1 to print the raw values of each status reading
 * (for calibrating a tuner against an HDHomeRun).
 *
 * HDHomeRun TUI - Copyright (C) 2025 - Mark J. Colombo
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/dvb/frontend.h>
#include <linux/dvb/dmx.h>
#include "tuner.h"
#include "ts_psi.h"
#include "tuner_dvb_conf.h"

#ifndef SYS_ATSC3
#define SYS_ATSC3 35                   // not in older kernel headers
#endif

#define MAX_ADAPTERS 16
#define STATUS_CACHE_MS 250
#define ATSC1_BPS 19392658             // 8VSB payload rate, as the HDHomeRun reports it

struct dvb_tuner {
    struct tuner base;                 // must be first
    int fe;                            // frontend, O_RDWR (or O_RDONLY if in use)
    bool read_only;
    int adapter;
    char fe_name[128];
    const struct dvb_tuner_conf *conf; // NULL: no entry for this tuner
    bool debug;
    int errors_logged;                 // HDHR_TUNER_DEBUG: TS errors printed this capture

    bool tuned;
    unsigned freq_hz;
    bool auto_mode;                    // tuned with "auto:" (only 8VSB to try here)

    // uncorrected blocks, for symbol quality
    bool have_ucb;
    unsigned long long last_ucb;

    // TS error counters (HDHomeRun te/ne/se), counted during TS captures
    long ts_te, ts_ne, ts_se;
    uint8_t cc[8192];

    struct ts_psi *psi;                // ATSC 1.0: PAT and VCT, for streaminfo

    struct timespec status_at;
    struct tuner_status status;
    int status_ret;
    char version[256];
};

struct dvb_capture {
    struct tuner_capture base;         // must be first
    struct dvb_tuner *dt;
    int dmx, dvr;
    uint8_t carry[188];
    size_t carry_len;
};

static struct dvb_tuner *D(struct tuner *t) { return (struct dvb_tuner *)t; }

static long ms_since(const struct timespec *t0)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!t0->tv_sec && !t0->tv_nsec) return 1L << 30;
    return (now.tv_sec - t0->tv_sec) * 1000 + (now.tv_nsec - t0->tv_nsec) / 1000000;
}

/* ---- US channel plan ------------------------------------------------- */

// RF channel -> centre frequency (Hz): the US plan, up to 69 (pre-repack)
static unsigned us_channel_hz(long ch)
{
    if (ch >= 2 && ch <= 4) return (57 + 6 * (ch - 2)) * 1000000u;
    if (ch >= 5 && ch <= 6) return (79 + 6 * (ch - 5)) * 1000000u;
    if (ch >= 7 && ch <= 13) return (177 + 6 * (ch - 7)) * 1000000u;
    if (ch >= 14 && ch <= 69) return (473 + 6 * (ch - 14)) * 1000000u;
    return 0;
}

static long us_hz_channel(unsigned hz)
{
    for (long ch = 2; ch <= 69; ch++) {
        unsigned c = us_channel_hz(ch);
        if (c && (hz > c ? hz - c : c - hz) < 1000000) return ch;
    }
    return 0;
}

/* ---- Discovery ------------------------------------------------------- */

static bool fe_has_delsys(int fe, int want)
{
    struct dtv_property p = { .cmd = DTV_ENUM_DELSYS };
    struct dtv_properties cmd = { .num = 1, .props = &p };
    if (ioctl(fe, FE_GET_PROPERTY, &cmd) != 0) return false;
    for (unsigned i = 0; i < p.u.buffer.len; i++)
        if (p.u.buffer.data[i] == want) return true;
    return false;
}

static bool fe_can_8vsb(int fe)
{
    if (fe_has_delsys(fe, SYS_ATSC)) return true;
    struct dvb_frontend_info fi;              // older drivers: the v3 capability bit
    return ioctl(fe, FE_GET_INFO, &fi) == 0 && (fi.caps & FE_CAN_8VSB);
}

// The cxd28xx backend's tuners: /dev/alprawN, and ATSC 3.0 on the frontend
static bool is_cxd28xx(int adapter, int fe)
{
    char path[64];
    snprintf(path, sizeof(path), "/dev/alpraw%d", adapter);
    int raw = open(path, O_RDONLY | O_NONBLOCK);
    if (raw < 0) return false;
    close(raw);
    return fe_has_delsys(fe, SYS_ATSC3);
}

static int read_hex_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    unsigned v;
    int ok = fscanf(f, "%x", &v);
    fclose(f);
    return ok == 1 ? (int)v : -1;
}

// USB vendor and product ID of an adapter, from sysfs: "device" is the USB
// interface (or the device); its idVendor is there or up to 3 levels up.
static bool usb_ids(int adapter, int *vendor, int *product)
{
    static const char *up[] = { "", "/..", "/../..", "/../../.." };
    for (int i = 0; i < 4; i++) {
        char path[160];
        snprintf(path, sizeof(path), "/sys/class/dvb/dvb%d.frontend0/device%s/idVendor", adapter, up[i]);
        int v = read_hex_file(path);
        if (v < 0) continue;
        snprintf(path, sizeof(path), "/sys/class/dvb/dvb%d.frontend0/device%s/idProduct", adapter, up[i]);
        int p = read_hex_file(path);
        if (p < 0) return false;
        *vendor = v;
        *product = p;
        return true;
    }
    return false;
}

static int dvb_discover(struct tuner_info list[], int max)
{
    int n = 0;
    for (int a = 0; a < MAX_ADAPTERS && n < max; a++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/dvb/adapter%d/frontend0", a);
        int fe = open(path, O_RDONLY | O_NONBLOCK);
        if (fe < 0) continue;
        bool ok = fe_can_8vsb(fe) && !is_cxd28xx(a, fe);
        struct dvb_frontend_info fi;
        char fe_name[sizeof(fi.name) + 1] = "";
        if (ok && ioctl(fe, FE_GET_INFO, &fi) == 0) snprintf(fe_name, sizeof(fe_name), "%s", fi.name);
        close(fe);
        if (!ok) continue;

        int vid = -1, pid = -1;
        const struct dvb_tuner_conf *conf = usb_ids(a, &vid, &pid) ? dvb_conf_find(vid, pid) : NULL;

        struct tuner_info *ti = &list[n++];
        memset(ti, 0, sizeof(*ti));
        ti->kind = TUNER_KIND_DVB;
        ti->tuner_index = a;
        ti->total_tuners_on_device = 1;
        snprintf(ti->addr, sizeof(ti->addr), "/dev/dvb/adapter%d", a);
        snprintf(ti->name, sizeof(ti->name), "DVB-%d", a);
        snprintf(ti->title, sizeof(ti->title), "Tuner DVB-%d (%.24s, %.70s)", a, ti->addr,
                 conf ? conf->description : fe_name[0] ? fe_name : "Linux DVB tuner");
    }
    return n;
}

/* ---- Open / close ---------------------------------------------------- */

static struct tuner *dvb_open(const struct tuner_info *info)
{
    struct dvb_tuner *dt = calloc(1, sizeof(*dt));
    char path[64];
    if (!dt) return NULL;
    dt->adapter = info->tuner_index;

    snprintf(path, sizeof(path), "/dev/dvb/adapter%d/frontend0", dt->adapter);
    dt->fe = open(path, O_RDWR | O_NONBLOCK);
    if (dt->fe < 0 && errno == EBUSY) {
        // Another program is tuning it: watch only
        dt->fe = open(path, O_RDONLY | O_NONBLOCK);
        dt->read_only = true;
    }
    if (dt->fe < 0) {
        free(dt);
        return NULL;
    }
    struct dvb_frontend_info fi;
    if (ioctl(dt->fe, FE_GET_INFO, &fi) == 0) snprintf(dt->fe_name, sizeof(dt->fe_name), "%s", fi.name);

    int vid = -1, pid = -1;
    if (usb_ids(dt->adapter, &vid, &pid)) dt->conf = dvb_conf_find(vid, pid);
    const char *dbg = getenv("HDHR_TUNER_DEBUG");
    dt->debug = dbg && *dbg && strcmp(dbg, "0");

    char ids[24] = "";
    if (vid >= 0) snprintf(ids, sizeof(ids), " [%04x:%04x]", vid, pid);
    snprintf(dt->version, sizeof(dt->version), "Linux DVB driver, %s%s%s%s",
             dt->conf ? dt->conf->description : dt->fe_name[0] ? dt->fe_name : "frontend", ids,
             dt->conf ? "" : " (not in usb_tuners.conf: signal levels are estimates)",
             dt->read_only ? " (in use by another program: read-only)" : "");
    memset(dt->cc, 0xFF, sizeof(dt->cc));

    if (dt->conf && dt->conf->open_delay_ms > 0) usleep((useconds_t)dt->conf->open_delay_ms * 1000);
    return &dt->base;
}

static void dvb_close(struct tuner *t)
{
    struct dvb_tuner *dt = D(t);
    ts_psi_close(dt->psi);
    close(dt->fe);
    free(dt);
}

static unsigned dvb_caps(struct tuner *t)
{
    (void)t;
    return TUNER_CAP_TS | TUNER_CAP_PROGRAMS;   // programs: ATSC 1.0 only
}

/* ---- Status ---------------------------------------------------------- */

// The raw values AtscInfo reads: version 5 statistics first (unless the
// tuner's entry says ForceV3), the version 3 calls for what they don't give
struct raw_signal {
    double ss, snr;                    // what the formulas get
    int ss_scale, snr_scale;           // FE_SCALE_* of a v5 value; FE_SCALE_NOT_AVAILABLE = v3
    bool have_ss, have_snr;
    long dbm, db;                      // decibel values, if the driver gives them
    bool have_ucb;
    unsigned long long ucb;            // uncorrected blocks so far
};

static void read_raw(struct dvb_tuner *dt, struct raw_signal *r)
{
    memset(r, 0, sizeof(*r));
    r->dbm = r->db = TUNER_NO_VALUE;
    bool v5 = false;
    struct dtv_property p[3];
    struct dtv_properties cmd = { .num = 3, .props = p };
    memset(p, 0, sizeof(p));
    p[0].cmd = DTV_STAT_SIGNAL_STRENGTH;
    p[1].cmd = DTV_STAT_CNR;
    p[2].cmd = DTV_STAT_ERROR_BLOCK_COUNT;
    if (!(dt->conf && dt->conf->force_v3) && ioctl(dt->fe, FE_GET_PROPERTY, &cmd) == 0) v5 = true;

    if (v5) {
        for (unsigned i = 0; i < p[0].u.st.len && i < MAX_DTV_STATS; i++) {
            struct dtv_stats *s = &p[0].u.st.stat[i];
            if (s->scale == FE_SCALE_DECIBEL) r->dbm = (long)lround(s->svalue / 1000.0);
        }
        if (p[0].u.st.len && p[0].u.st.stat[0].scale != FE_SCALE_NOT_AVAILABLE) {
            r->ss = p[0].u.st.stat[0].scale == FE_SCALE_DECIBEL ? (double)p[0].u.st.stat[0].svalue
                                                                : (double)p[0].u.st.stat[0].uvalue;
            r->ss_scale = p[0].u.st.stat[0].scale;
            r->have_ss = true;
        }
        for (unsigned i = 0; i < p[1].u.st.len && i < MAX_DTV_STATS; i++) {
            struct dtv_stats *s = &p[1].u.st.stat[i];
            if (s->scale == FE_SCALE_DECIBEL) r->db = (long)lround(s->svalue / 1000.0);
        }
        if (p[1].u.st.len && p[1].u.st.stat[0].scale != FE_SCALE_NOT_AVAILABLE) {
            r->snr = p[1].u.st.stat[0].scale == FE_SCALE_DECIBEL ? (double)p[1].u.st.stat[0].svalue
                                                                 : (double)p[1].u.st.stat[0].uvalue;
            r->snr_scale = p[1].u.st.stat[0].scale;
            r->have_snr = true;
        }
        if (p[2].u.st.len && p[2].u.st.stat[0].scale == FE_SCALE_COUNTER) {
            r->ucb = p[2].u.st.stat[0].uvalue;
            r->have_ucb = true;
        }
    }
    uint16_t v16;
    if (!r->have_ss && ioctl(dt->fe, FE_READ_SIGNAL_STRENGTH, &v16) == 0) {
        r->ss = v16;
        r->ss_scale = FE_SCALE_NOT_AVAILABLE;
        r->have_ss = true;
    }
    if (!r->have_snr && ioctl(dt->fe, FE_READ_SNR, &v16) == 0) {
        r->snr = v16;
        r->snr_scale = FE_SCALE_NOT_AVAILABLE;
        r->have_snr = true;
    }
    uint32_t v32;
    if (!r->have_ucb && ioctl(dt->fe, FE_READ_UNCORRECTED_BLOCKS, &v32) == 0) {
        r->ucb = v32;
        r->have_ucb = true;
    }
}

// Without an entry for the tuner: the driver's own 0-100% (relative)
// scale, else a rough guess from dBm / dB, else raw taken as 0-65535
static int default_percent(double v, int scale, bool snr)
{
    double pct;
    if (scale == FE_SCALE_RELATIVE) pct = v * 100.0 / 65535.0;
    else if (scale == FE_SCALE_DECIBEL) pct = snr ? (v / 1000.0) * 100.0 / 30.0 : (v / 1000.0 + 100.0) * 100.0 / 60.0;
    else pct = v * 100.0 / 65535.0;
    long r = lround(pct);
    return r < 0 ? 0 : r > 100 ? 100 : (int)r;
}

static int dvb_get_status(struct tuner *t, struct tuner_status *st)
{
    struct dvb_tuner *dt = D(t);

    if (ms_since(&dt->status_at) >= STATUS_CACHE_MS) {
        struct tuner_status *s = &dt->status;
        enum fe_status fst = 0;

        clock_gettime(CLOCK_MONOTONIC, &dt->status_at);
        memset(s, 0, sizeof(*s));
        s->strength_dbm = s->snr_db = s->bps = s->pps = TUNER_NO_VALUE;
        if (ioctl(dt->fe, FE_READ_STATUS, &fst) < 0) {
            dt->status_ret = -1;
            *st = *s;
            return -1;
        }
        bool locked = fst & FE_HAS_LOCK;

        if (!dt->tuned) {                       // tuned by someone else: where?
            struct dtv_property p = { .cmd = DTV_FREQUENCY };
            struct dtv_properties cmd = { .num = 1, .props = &p };
            if (ioctl(dt->fe, FE_GET_PROPERTY, &cmd) == 0) dt->freq_hz = p.u.data;
        }

        struct raw_signal r;
        read_raw(dt, &r);
        const struct dvb_tuner_conf *c = dt->conf;
        if (r.have_ss) {
            if (!(c && c->ss_scale[0] && dvb_conf_scale(c->ss_scale, "ss", r.ss, &s->signal_strength)))
                s->signal_strength = default_percent(r.ss, r.ss_scale, false);
        }
        if (r.have_snr && locked) {
            if (!(c && c->snr_scale[0] && dvb_conf_scale(c->snr_scale, "snr", r.snr, &s->signal_to_noise_quality)))
                s->signal_to_noise_quality = default_percent(r.snr, r.snr_scale, true);
        }
        s->strength_dbm = r.dbm;
        if (locked) s->snr_db = r.db;

        // Symbol quality: 100 while no blocks come out uncorrected (the
        // HDHomeRun's meaning), less as they do. Not from the driver's BER:
        // that's measured before error correction, so it isn't zero on a
        // perfectly good signal. Without a block count, 100 when locked
        // (the TS error count still catches what's lost).
        if (locked) {
            s->symbol_error_quality = 100;
            if (r.have_ucb && dt->have_ucb && r.ucb > dt->last_ucb) {
                unsigned long long d = r.ucb - dt->last_ucb;
                s->symbol_error_quality = d >= 10 ? 0 : (int)(90 - 10 * (d - 1));
            }
        }
        dt->have_ucb = r.have_ucb;
        dt->last_ucb = r.ucb;

        if (dt->debug)
            fprintf(stderr, "tuner_dvb: adapter %d%s lock %d raw ss %.0f (scale %d) snr %.0f (scale %d) ucb %s%llu"
                            " -> ss %d%% snq %d%% seq %d%%\n", dt->adapter, dt->read_only ? " (read-only)" : "",
                    locked, r.ss, r.ss_scale, r.snr, r.snr_scale, r.have_ucb ? "" : "n/a ", r.ucb,
                    s->signal_strength, s->signal_to_noise_quality, s->symbol_error_quality);

        long ch = us_hz_channel(dt->freq_hz);
        char where[24];
        if (ch) snprintf(where, sizeof(where), "%ld", ch);
        else snprintf(where, sizeof(where), "%u", dt->freq_hz);
        if (!dt->freq_hz) snprintf(s->channel, sizeof(s->channel), "none");
        else snprintf(s->channel, sizeof(s->channel), "%s:%s", dt->auto_mode ? "auto" : "8vsb", where);
        snprintf(s->lock_str, sizeof(s->lock_str), "%s", locked ? "8vsb" : "none");
        if (locked) s->bps = ATSC1_BPS;
        dt->status_ret = 1;
    }
    *st = dt->status;
    return dt->status_ret;
}

static int dvb_get_errors(struct tuner *t, struct tuner_errors *err)
{
    struct dvb_tuner *dt = D(t);
    err->transport = dt->ts_te;
    err->network = dt->ts_ne;
    err->sequence = dt->ts_se;
    return 1;
}

static int dvb_get_version(struct tuner *t, const char **text)
{
    *text = D(t)->version;
    return 1;
}

/* ---- Tuning ---------------------------------------------------------- */

/*
 * "auto:<x>", "8vsb:<x>" or "<x>", where <x> is an RF channel (2-69), a
 * frequency in MHz, or in Hz. ATSC 3.0 specs are refused: these tuners
 * can't receive it.
 */
/* ATSC 1.0 programs: the PAT and VCT, collected by section filters on the
 * demux while locked (ts_psi.c), in the HDHomeRun's streaminfo format.
 * Retuning, or losing the lock, starts over. */
static int dvb_get_streaminfo(struct tuner *t, const char **text)
{
    struct dvb_tuner *dt = D(t);
    struct tuner_status st;
    if (dvb_get_status(t, &st) <= 0 || strcmp(st.lock_str, "8vsb") != 0) {
        ts_psi_close(dt->psi);
        dt->psi = NULL;
        return 0;
    }
    if (dt->psi && strcmp(ts_psi_key(dt->psi), st.channel) != 0) {
        ts_psi_close(dt->psi);
        dt->psi = NULL;
    }
    if (!dt->psi) dt->psi = ts_psi_open(dt->adapter, st.channel);
    const char *s = ts_psi_streaminfo(dt->psi);
    if (!s) return 0;
    *text = s;
    return 1;
}

static int dvb_set_channel(struct tuner *t, const char *spec)
{
    struct dvb_tuner *dt = D(t);
    char buf[64], *where;
    bool auto_mode = true;

    if (dt->read_only) return -1;
    snprintf(buf, sizeof(buf), "%s", spec);
    where = buf;
    if (!strncmp(where, "auto:", 5)) where += 5;
    else if (!strncmp(where, "8vsb:", 5)) { where += 5; auto_mode = false; }
    else if (!strncmp(where, "atsc3:", 6)) return -1;
    char *colon = strchr(where, ':');
    if (colon) *colon = '\0';

    unsigned long x = strtoul(where, NULL, 10);
    unsigned hz = x <= 69 ? us_channel_hz((long)x) : x < 1000000 ? (unsigned)(x * 1000000) : (unsigned)x;
    if (!hz) return -1;

    // Already there and locked: nothing to do (captures restore the channel)
    enum fe_status fst = 0;
    if (dt->tuned && hz == dt->freq_hz && ioctl(dt->fe, FE_READ_STATUS, &fst) == 0 && (fst & FE_HAS_LOCK)) {
        dt->auto_mode = auto_mode;
        return 1;
    }

    struct dtv_property p[4];
    struct dtv_properties cmd = { .props = p };
    memset(p, 0, sizeof(p));
    p[0].cmd = DTV_CLEAR;
    cmd.num = 1;
    if (ioctl(dt->fe, FE_SET_PROPERTY, &cmd) < 0) return -1;
    memset(p, 0, sizeof(p));
    p[0].cmd = DTV_DELIVERY_SYSTEM; p[0].u.data = SYS_ATSC;
    p[1].cmd = DTV_FREQUENCY;       p[1].u.data = hz;
    p[2].cmd = DTV_MODULATION;      p[2].u.data = VSB_8;
    p[3].cmd = DTV_TUNE;
    cmd.num = 4;
    if (ioctl(dt->fe, FE_SET_PROPERTY, &cmd) < 0) return -1;

    dt->tuned = true;
    dt->freq_hz = hz;
    dt->auto_mode = auto_mode;
    dt->have_ucb = false;                       // new channel: start counting again
    memset(&dt->status_at, 0, sizeof(dt->status_at));
    return 1;
}

static int dvb_wait_for_lock(struct tuner *t)
{
    struct dvb_tuner *dt = D(t);
    enum fe_status fst = 0;
    for (int i = 0; i < 50; i++) {
        if (ioctl(dt->fe, FE_READ_STATUS, &fst) == 0 && (fst & FE_HAS_LOCK)) {
            memset(&dt->status_at, 0, sizeof(dt->status_at));
            return 1;
        }
        usleep(100000);
    }
    return 0;
}

static int dvb_get_channel_list(struct tuner *t, unsigned int *channels, int max)
{
    (void)t;
    int n = 0;
    for (unsigned ch = 2; ch <= 36 && n < max; ch++) channels[n++] = ch;
    return n;
}

/* ---- TS capture ------------------------------------------------------ */

static struct tuner_capture *dvb_capture_start(struct tuner *t, enum tuner_capture_format fmt,
                                               unsigned rf_channel, const char *spec_suffix,
                                               int duration_s, char *debug_url, size_t debug_len,
                                               char *err, size_t errlen)
{
    struct dvb_tuner *dt = D(t);
    (void)rf_channel; (void)spec_suffix; (void)duration_s;

    if (fmt != CAPTURE_TS) {
        snprintf(err, errlen, "This tuner can only capture ATSC 1.0 transport streams.");
        return NULL;
    }
    struct dvb_capture *c = calloc(1, sizeof(*c));
    if (!c) {
        snprintf(err, errlen, "Out of memory.");
        return NULL;
    }
    c->dt = dt;

    // Whole transport stream: an all-PIDs (0x2000) filter on the demux,
    // output to the dvr device
    char path[64];
    snprintf(path, sizeof(path), "/dev/dvb/adapter%d/demux0", dt->adapter);
    c->dmx = open(path, O_RDWR | O_NONBLOCK);
    if (c->dmx < 0) {
        snprintf(err, errlen, "Error: can't open %s: %s", path, strerror(errno));
        free(c);
        return NULL;
    }
    ioctl(c->dmx, DMX_SET_BUFFER_SIZE, 8 * 1024 * 1024);
    struct dmx_pes_filter_params f;
    memset(&f, 0, sizeof(f));
    f.pid = 0x2000;
    f.input = DMX_IN_FRONTEND;
    f.output = DMX_OUT_TS_TAP;
    f.pes_type = DMX_PES_OTHER;
    f.flags = DMX_IMMEDIATE_START;
    if (ioctl(c->dmx, DMX_SET_PES_FILTER, &f) < 0) {
        snprintf(err, errlen, "Error: demux filter: %s", strerror(errno));
        close(c->dmx);
        free(c);
        return NULL;
    }
    snprintf(path, sizeof(path), "/dev/dvb/adapter%d/dvr0", dt->adapter);
    c->dvr = open(path, O_RDONLY | O_NONBLOCK);
    if (c->dvr < 0) {
        snprintf(err, errlen, "Error: can't open %s: %s", path, strerror(errno));
        close(c->dmx);
        free(c);
        return NULL;
    }
    // The stream reaches us through the dvr device's buffer, so that's the
    // one to enlarge (about 3 s at 19.4 Mb/s; the default is under 1 s)
    ioctl(c->dvr, DMX_SET_BUFFER_SIZE, 8 * 1024 * 1024);
    memset(dt->cc, 0xFF, sizeof(dt->cc));
    dt->errors_logged = 0;
    if (debug_url && debug_len) snprintf(debug_url, debug_len, "%s (all PIDs)", path);
    return &c->base;
}

/*
 * TS error counters, as the HDHomeRun keeps them: transport errors (TEI
 * set), sequence errors (continuity counter jumps), network errors (here:
 * demux buffer overflows, i.e. data lost before it reached us).
 */
static void count_ts_packet(struct dvb_tuner *dt, const uint8_t *pkt)
{
    if (pkt[1] & 0x80) {
        dt->ts_te++;
        if (dt->debug && dt->errors_logged < 20) {
            dt->errors_logged++;
            fprintf(stderr, "tuner_dvb: adapter %d: transport error (TEI set)\n", dt->adapter);
        }
        // Don't count the gap it leaves as a sequence error as well
        dt->cc[((pkt[1] & 0x1F) << 8) | pkt[2]] = 0xFF;
        return;
    }
    unsigned pid = ((pkt[1] & 0x1F) << 8) | pkt[2];
    if (pid == 0x1FFF) return;
    unsigned afc = (pkt[3] >> 4) & 3, cc = pkt[3] & 0x0F;
    if (!(afc & 1)) return;
    bool discontinuity = (afc & 2) && pkt[4] > 0 && (pkt[5] & 0x80);
    uint8_t last = dt->cc[pid];
    if (last != 0xFF && !discontinuity && cc != last && cc != ((last + 1) & 0x0F)) {
        dt->ts_se++;
        if (dt->debug && dt->errors_logged < 20) {
            dt->errors_logged++;
            fprintf(stderr, "tuner_dvb: adapter %d: sequence error on PID 0x%04x: continuity %u after %u\n",
                    dt->adapter, pid, cc, last);
        }
    }
    dt->cc[pid] = (uint8_t)cc;
}

static void count_ts(struct dvb_capture *c, const uint8_t *buf, size_t n)
{
    size_t i = 0;
    if (c->carry_len) {
        size_t need = 188 - c->carry_len, take = n < need ? n : need;
        memcpy(c->carry + c->carry_len, buf, take);
        c->carry_len += take;
        i = take;
        if (c->carry_len < 188) return;
        if (c->carry[0] == 0x47) count_ts_packet(c->dt, c->carry);
        c->carry_len = 0;
    }
    while (i + 188 <= n) {
        if (buf[i] != 0x47) { i++; continue; }
        count_ts_packet(c->dt, buf + i);
        i += 188;
    }
    if (i < n) {
        c->carry_len = n - i;
        memcpy(c->carry, buf + i, c->carry_len);
    }
}

static long dvb_capture_read(struct tuner_capture *base, uint8_t *buf, size_t len)
{
    struct dvb_capture *c = (struct dvb_capture *)base;
    ssize_t n = read(c->dvr, buf, len);
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR) return 0;
        if (errno == EOVERFLOW) {
            c->dt->ts_ne++;
            if (c->dt->debug) fprintf(stderr, "tuner_dvb: adapter %d: network error (the dvr buffer overflowed)\n", c->dt->adapter);
            return 0;
        }
        return -2;
    }
    count_ts(c, buf, (size_t)n);
    return (long)n;
}

static void dvb_capture_stop(struct tuner_capture *base)
{
    struct dvb_capture *c = (struct dvb_capture *)base;
    close(c->dvr);
    close(c->dmx);
    free(c);
}

const struct tuner_backend tuner_backend_dvb = {
    .name = "linux-dvb",
    .discover = dvb_discover,
    .open = dvb_open,
    .close = dvb_close,
    .caps = dvb_caps,
    .get_streaminfo = dvb_get_streaminfo,
    .get_status = dvb_get_status,
    .get_errors = dvb_get_errors,
    .get_version = dvb_get_version,
    .set_channel = dvb_set_channel,
    .wait_for_lock = dvb_wait_for_lock,
    .get_channel_list = dvb_get_channel_list,
    .capture_start = dvb_capture_start,
    .capture_read = dvb_capture_read,
    .capture_stop = dvb_capture_stop,
};
