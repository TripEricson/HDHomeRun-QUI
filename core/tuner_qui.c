/*
 * tuner_qui.c
 *
 * The QUI's HDHomeRun backend for the TUI's common tuner interface
 * (tuner.h). The QUI talks to HDHomeRuns through libhdhomerun directly;
 * this backend is only what the shared files need from one -- l1_details.c
 * (L1 Info window, details .txt) reads PLP info, stream info, the firmware
 * version and the L1 string through it. Unlike the TUI's tuner_hdhr.c it
 * uses no POSIX sockets, so it also builds on Windows.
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <hdhomerun.h>
#include "tuner.h"

struct qui_hdhr_tuner {
    struct tuner base;                 /* must be first */
    struct hdhomerun_device_t *hd;
};

static struct qui_hdhr_tuner *Q(struct tuner *t) { return (struct qui_hdhr_tuner *)t; }

/* Fetch a variable, logging the device's error text if it refuses */
static int get_logged(struct tuner *t, const char *name, const char **out)
{
    char *val = NULL;
    char *err = NULL;
    int r = hdhomerun_device_get_var(Q(t)->hd, name, &val, &err);
    if (r > 0 && val) {
        *out = val;
        return 1;
    }
    fprintf(stderr, "tuner_qui: get %s failed (%d): %s\n", name, r,
            err ? err : (r < 0 ? "communication error" : "no value"));
    return r > 0 ? 0 : r;
}

/* info->addr is the device's IP address (or ID); info->tuner_index the tuner */
static struct tuner *qui_open(const struct tuner_info *info)
{
    struct qui_hdhr_tuner *qt = calloc(1, sizeof(*qt));
    if (!qt) return NULL;
    qt->hd = hdhomerun_device_create_from_str(info->addr, NULL);
    if (!qt->hd) {
        free(qt);
        return NULL;
    }
    hdhomerun_device_set_tuner(qt->hd, info->tuner_index);
    return &qt->base;
}

static void qui_close(struct tuner *t)
{
    hdhomerun_device_destroy(Q(t)->hd);
    free(t);
}

static int qui_get_plpinfo(struct tuner *t, const char **out)
{
    char name[32];
    snprintf(name, sizeof(name), "/tuner%d/plpinfo", t->info.tuner_index);
    return get_logged(t, name, out);
}

static int qui_get_streaminfo(struct tuner *t, const char **out)
{
    char name[32];
    snprintf(name, sizeof(name), "/tuner%d/streaminfo", t->info.tuner_index);
    return get_logged(t, name, out);
}

static int qui_get_version(struct tuner *t, const char **out)
{
    return get_logged(t, "/sys/version", out);
}

static int qui_get_l1_string(struct tuner *t, const char **out)
{
    char *raw = NULL;
    char *s = NULL;
    struct hdhomerun_tuner_status_t status;
    char path[32];

    /* Same gate as the window: only models that report dBm ("ss=NN(-xx dBm)")
     * have /tunerN/l1detail. */
    if (hdhomerun_device_get_tuner_status(Q(t)->hd, &raw, &status) <= 0 || !raw) return 0;
    {
        const char *ss = strstr(raw, "ss=");
        if (!ss || !strchr(ss, '(')) return 0;
    }

    snprintf(path, sizeof(path), "/tuner%d/l1detail", t->info.tuner_index);
    if (hdhomerun_device_get_var(Q(t)->hd, path, &s, NULL) <= 0 || !s || !s[0]) return 0;
    *out = s;
    return 1;
}

const struct tuner_backend tuner_backend_hdhr = {
    .name = "hdhomerun (QUI)",
    .open = qui_open,
    .close = qui_close,
    .get_plpinfo = qui_get_plpinfo,
    .get_streaminfo = qui_get_streaminfo,
    .get_version = qui_get_version,
    .get_l1_string = qui_get_l1_string,
};
