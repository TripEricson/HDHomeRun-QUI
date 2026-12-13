/*
 * ts_psi.c - TSID and programs of an ATSC 1.0 transport stream, from the
 * PAT and PSIP virtual channel table (see ts_psi.h)
 *
 * Copyright (C) 2026 Mark J. Colombo
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License, version 3 or later.
 */
#define _GNU_SOURCE
#include "ts_psi.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/dvb/dmx.h>

#define MAX_PROGRAMS 64

struct vchannel {
    int program, major, minor, tsid;
    bool encrypted;
    char name[16];
};

struct ts_psi {
    int pat_fd, vct_fd;
    char key[64];

    bool have_pat;
    int tsid, pat_version;
    int programs[MAX_PROGRAMS], n_programs;

    struct vchannel vc[MAX_PROGRAMS];
    int n_vc;

    char text[4096];
};

uint32_t ts_psi_crc32(const uint8_t *d, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint32_t)d[i] << 24;
        for (int b = 0; b < 8; b++) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
    }
    return crc;   // 0 over a whole section, CRC included, when it's intact
}

static int open_filter(int adapter, uint16_t pid, uint8_t table, uint8_t mask)
{
    char path[64];
    snprintf(path, sizeof(path), "/dev/dvb/adapter%d/demux0", adapter);
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct dmx_sct_filter_params f;
    memset(&f, 0, sizeof(f));
    f.pid = pid;
    f.filter.filter[0] = table;
    f.filter.mask[0] = mask;
    f.flags = DMX_IMMEDIATE_START | DMX_CHECK_CRC;
    if (ioctl(fd, DMX_SET_FILTER, &f) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

struct ts_psi *ts_psi_new(void)
{
    struct ts_psi *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->pat_fd = p->vct_fd = -1;
    p->pat_version = -1;
    return p;
}

struct ts_psi *ts_psi_open(int adapter, const char *key)
{
    struct ts_psi *p = ts_psi_new();
    if (!p) return NULL;
    snprintf(p->key, sizeof(p->key), "%s", key ? key : "");
    p->pat_fd = open_filter(adapter, 0x0000, 0x00, 0xFF);
    p->vct_fd = open_filter(adapter, 0x1FFB, 0xC8, 0xFE);   // TVCT (0xC8) or CVCT (0xC9)
    if (p->pat_fd < 0) {
        ts_psi_close(p);
        return NULL;
    }
    return p;
}

void ts_psi_close(struct ts_psi *p)
{
    if (!p) return;
    if (p->pat_fd >= 0) close(p->pat_fd);
    if (p->vct_fd >= 0) close(p->vct_fd);
    free(p);
}

const char *ts_psi_key(const struct ts_psi *p) { return p ? p->key : ""; }

static int take_pat(struct ts_psi *p, const uint8_t *s, size_t len)
{
    int tsid = (s[3] << 8) | s[4];
    int version = (s[5] >> 1) & 0x1F;
    if (!(s[5] & 1)) return -1;                     // not yet current
    if (version != p->pat_version || tsid != p->tsid) {
        p->n_programs = 0;                          // a new PAT replaces the old one
        p->pat_version = version;
        p->tsid = tsid;
    }
    for (size_t i = 8; i + 4 <= len - 4; i += 4) {
        int program = (s[i] << 8) | s[i + 1];
        if (program == 0) continue;                 // the network PID
        bool known = false;
        for (int k = 0; k < p->n_programs; k++) known |= p->programs[k] == program;
        if (!known && p->n_programs < MAX_PROGRAMS) p->programs[p->n_programs++] = program;
    }
    p->have_pat = true;
    return 0;
}

static int take_vct(struct ts_psi *p, const uint8_t *s, size_t len)
{
    if (len < 10 + 4) return -1;
    if (!(s[5] & 1)) return -1;
    int n = s[9];
    size_t o = 10;
    for (int c = 0; c < n; c++) {
        if (o + 32 > len - 4) return -1;
        const uint8_t *ch = s + o;
        struct vchannel v;
        memset(&v, 0, sizeof(v));
        // short_name: 7 UTF-16BE code units; keep the printable ASCII ones
        int k = 0;
        for (int u = 0; u < 7; u++) {
            unsigned cu = (ch[2 * u] << 8) | ch[2 * u + 1];
            if (cu >= 0x20 && cu < 0x7F) v.name[k++] = (char)cu;
            else if (cu == 0) break;
            else v.name[k++] = '?';
        }
        while (k > 0 && v.name[k - 1] == ' ') k--;
        v.name[k] = 0;
        v.major = ((ch[14] & 0x0F) << 6) | (ch[15] >> 2);
        v.minor = ((ch[15] & 0x03) << 8) | ch[16];
        v.tsid = (ch[22] << 8) | ch[23];
        v.program = (ch[24] << 8) | ch[25];
        v.encrypted = (ch[26] & 0x20) != 0;
        size_t dlen = ((ch[30] & 0x03) << 8) | ch[31];
        o += 32 + dlen;
        if (v.program == 0 || v.program == 0xFFFF) continue;   // analog or inactive
        int slot = -1;
        for (int i = 0; i < p->n_vc; i++) if (p->vc[i].program == v.program && p->vc[i].tsid == v.tsid) slot = i;
        if (slot < 0 && p->n_vc < MAX_PROGRAMS) slot = p->n_vc++;
        if (slot >= 0) p->vc[slot] = v;
    }
    return 0;
}

int ts_psi_take_section(struct ts_psi *p, const uint8_t *s, size_t len)
{
    if (len < 12) return -1;
    size_t sec_len = (((size_t)s[1] & 0x0F) << 8) | s[2];
    if (sec_len + 3 > len || sec_len < 9) return -1;
    len = sec_len + 3;
    if (!(s[1] & 0x80)) return -1;                  // not a long-form section
    if (ts_psi_crc32(s, len) != 0) return -1;
    if (s[0] == 0x00) return take_pat(p, s, len);
    if (s[0] == 0xC8 || s[0] == 0xC9) return take_vct(p, s, len);
    return -1;
}

static void drain(struct ts_psi *p, int fd)
{
    if (fd < 0) return;
    uint8_t buf[4096];
    for (int i = 0; i < 16; i++) {                  // one section per read
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) {
            if (n < 0 && errno == EOVERFLOW) continue;
            break;
        }
        ts_psi_take_section(p, buf, (size_t)n);
    }
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

const char *ts_psi_streaminfo(struct ts_psi *p)
{
    if (!p) return NULL;
    drain(p, p->pat_fd);
    drain(p, p->vct_fd);
    if (!p->have_pat) return NULL;

    int progs[MAX_PROGRAMS];
    memcpy(progs, p->programs, sizeof(int) * p->n_programs);
    qsort(progs, p->n_programs, sizeof(int), cmp_int);
    size_t used = 0;
    p->text[0] = 0;
    for (int i = 0; i < p->n_programs && used < sizeof(p->text) - 64; i++) {
        const struct vchannel *v = NULL;
        // (a VCT can also describe other multiplexes' channels)
        for (int k = 0; k < p->n_vc; k++) if (p->vc[k].program == progs[i] && p->vc[k].tsid == p->tsid) v = &p->vc[k];
        if (v)
            used += snprintf(p->text + used, sizeof(p->text) - used, "%d: %d.%d %s%s\n", progs[i], v->major, v->minor,
                             v->name, v->encrypted ? " (encrypted)" : "");
        else
            used += snprintf(p->text + used, sizeof(p->text) - used, "%d: 0\n", progs[i]);
    }
    snprintf(p->text + used, sizeof(p->text) - used, "tsid=0x%04X\n", p->tsid);
    return p->text;
}
