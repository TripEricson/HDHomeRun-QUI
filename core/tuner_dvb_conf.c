/*
 * tuner_dvb_conf.c
 *
 * usb_tuners.conf (AtscInfo's tuner_devices.conf format) and its scaling
 * formulas. See tuner_dvb_conf.h.
 *
 * HDHomeRun TUI - Copyright (C) 2025 - Mark J. Colombo
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tuner_dvb_conf.h"
#include "tuner_dvb_builtin.h"

#define MAX_ENTRIES 64

static struct dvb_tuner_conf entries[MAX_ENTRIES];
static int n_entries;
static bool loaded;

/* ---- Formulas -------------------------------------------------------- */

// Recursive descent over the text, evaluating as it goes:
//   expr    := term { ('+' | '-') term }
//   term    := factor { ('*' | '/') factor }
//   factor  := ['+' | '-'] ( number | name | name '(' expr {',' expr} ')' | '(' expr ')' )
struct parser {
    const char *p;
    const char *var;
    double value;
    bool ok;
};

static void skip_ws(struct parser *ps)
{
    while (isspace((unsigned char)*ps->p)) ps->p++;
}

static double expr(struct parser *ps);

static double factor(struct parser *ps)
{
    skip_ws(ps);
    if (*ps->p == '+' || *ps->p == '-') {
        bool neg = *ps->p++ == '-';
        double v = factor(ps);
        return neg ? -v : v;
    }
    if (*ps->p == '(') {
        ps->p++;
        double v = expr(ps);
        skip_ws(ps);
        if (*ps->p != ')') { ps->ok = false; return 0; }
        ps->p++;
        return v;
    }
    if (isdigit((unsigned char)*ps->p) || *ps->p == '.') {
        char *end;
        double v = strtod(ps->p, &end);
        if (end == ps->p) { ps->ok = false; return 0; }
        ps->p = end;
        return v;
    }
    if (isalpha((unsigned char)*ps->p) || *ps->p == '_') {
        char name[32];
        int n = 0;
        while ((isalnum((unsigned char)*ps->p) || *ps->p == '_') && n < 31) name[n++] = *ps->p++;
        name[n] = '\0';
        skip_ws(ps);
        if (*ps->p != '(') {
            if (!strcmp(name, ps->var)) return ps->value;
            ps->ok = false;                     // unknown name
            return 0;
        }
        // A function: its arguments
        double a[5];
        int argc = 0;
        ps->p++;
        skip_ws(ps);
        if (*ps->p != ')') {
            for (;;) {
                double v = expr(ps);
                if (argc < 5) a[argc] = v;
                argc++;
                skip_ws(ps);
                if (*ps->p == ',') { ps->p++; continue; }
                break;
            }
        }
        if (*ps->p != ')') { ps->ok = false; return 0; }
        ps->p++;
        if (!strcmp(name, "min") && argc == 2) return a[0] < a[1] ? a[0] : a[1];
        if (!strcmp(name, "max") && argc == 2) return a[0] > a[1] ? a[0] : a[1];
        if (!strcmp(name, "minmax") && argc == 3) return a[1] > a[0] ? a[1] : (a[2] < a[0] ? a[2] : a[0]);
        if (!strcmp(name, "map") && argc == 5) return (a[1] > a[0] || a[2] < a[0]) ? a[4] : a[3];
        ps->ok = false;                         // unknown function, or wrong argument count
        return 0;
    }
    ps->ok = false;
    return 0;
}

static double term(struct parser *ps)
{
    double v = factor(ps);
    for (;;) {
        skip_ws(ps);
        if (*ps->p == '*') { ps->p++; v *= factor(ps); }
        else if (*ps->p == '/') { ps->p++; v /= factor(ps); }
        else return v;
    }
}

static double expr(struct parser *ps)
{
    double v = term(ps);
    for (;;) {
        skip_ws(ps);
        if (*ps->p == '+') { ps->p++; v += term(ps); }
        else if (*ps->p == '-') { ps->p++; v -= term(ps); }
        else return v;
    }
}

int dvb_conf_eval(const char *formula, const char *name, double value, double *result)
{
    struct parser ps = { formula, name, value, true };
    double v = expr(&ps);
    skip_ws(&ps);
    if (!ps.ok || *ps.p || !isfinite(v)) return 0;
    *result = v;
    return 1;
}

int dvb_conf_scale(const char *formula, const char *name, double value, int *percent)
{
    double v;
    if (!dvb_conf_eval(formula, name, value, &v)) return 0;
    long r = lround(v);
    *percent = r < 0 ? 0 : r > 100 ? 100 : (int)r;
    return 1;
}

/* ---- The file -------------------------------------------------------- */

static void trim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    char *b = s;
    while (isspace((unsigned char)*b)) b++;
    if (b != s) memmove(s, b, strlen(b) + 1);
}

// A finished entry goes in, replacing one with the same IDs
static void add_entry(const struct dvb_tuner_conf *e, const char *source)
{
    if (e->vendor_id < 0 || e->product_id < 0) return;   // e.g. "HDHomeRun BDA Tuner"
    double v;
    if (e->ss_scale[0] && !dvb_conf_eval(e->ss_scale, "ss", 1000, &v)) {
        fprintf(stderr, "%s: \"%s\": bad SignalScale formula: %s\n", source, e->description, e->ss_scale);
        return;
    }
    if (e->snr_scale[0] && !dvb_conf_eval(e->snr_scale, "snr", 1000, &v)) {
        fprintf(stderr, "%s: \"%s\": bad SnrScale formula: %s\n", source, e->description, e->snr_scale);
        return;
    }
    for (int i = 0; i < n_entries; i++) {
        if (entries[i].vendor_id == e->vendor_id && entries[i].product_id == e->product_id) {
            entries[i] = *e;
            return;
        }
    }
    if (n_entries < MAX_ENTRIES) entries[n_entries++] = *e;
}

int dvb_conf_load_text(const char *text, const char *source)
{
    struct dvb_tuner_conf cur;
    bool have = false, in_tuners = false;
    int before = n_entries, added = 0;
    const char *p = text;

    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? nl + 1 : p + len;

        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        trim(line);
        if (!line[0]) continue;
        if (line[0] == '[') {
            if (have) { add_entry(&cur, source); added++; have = false; }
            in_tuners = !strncmp(line, "[USB Tuners]", 12);
            continue;
        }
        if (!in_tuners) continue;              // [Variables]: not used

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char key[64], *value = eq + 1;
        snprintf(key, sizeof(key), "%.63s", line);
        trim(key);
        trim(value);

        // An OS in front of the key: only Linux lines (and unprefixed ones) count
        char *sp = strpbrk(key, " \t");
        if (sp) {
            *sp = '\0';
            char *k = sp + 1;
            while (isspace((unsigned char)*k)) k++;
            if (strcmp(key, "Linux")) continue;
            memmove(key, k, strlen(k) + 1);
        }

        if (!strcmp(key, "Description")) {
            if (have) { add_entry(&cur, source); added++; }
            memset(&cur, 0, sizeof(cur));
            cur.vendor_id = cur.product_id = -1;
            cur.ber_supported = true;
            char *v = value;
            if (*v == '"') { v++; char *q = strchr(v, '"'); if (q) *q = '\0'; }
            snprintf(cur.description, sizeof(cur.description), "%s", v);
            have = true;
            continue;
        }
        if (!have) continue;
        bool yes = !strcasecmp(value, "true") || !strcmp(value, "1");
        if (!strcmp(key, "VendorID")) cur.vendor_id = (int)strtol(value, NULL, 0);
        else if (!strcmp(key, "ProductID")) cur.product_id = (int)strtol(value, NULL, 0);
        else if (!strcmp(key, "SignalScale")) snprintf(cur.ss_scale, sizeof(cur.ss_scale), "%s", value);
        else if (!strcmp(key, "SnrScale")) snprintf(cur.snr_scale, sizeof(cur.snr_scale), "%s", value);
        else if (!strcmp(key, "ForceV3")) cur.force_v3 = yes;
        else if (!strcmp(key, "BERSupported")) cur.ber_supported = yes;
        else if (!strcmp(key, "OpenDelay")) cur.open_delay_ms = atoi(value);
        // TuneLockTries, DisableScanMeter, ...: AtscInfo's scan timing, not needed here
    }
    if (have) { add_entry(&cur, source); added++; }
    (void)before;
    return added;
}

static void load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char *text = NULL;
    size_t size = 0, used = 0;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (used + n + 1 > size) {
            size = (used + n + 1) * 2;
            char *t = realloc(text, size);
            if (!t) break;
            text = t;
        }
        memcpy(text + used, buf, n);
        used += n;
    }
    fclose(f);
    if (text) {
        text[used] = '\0';
        dvb_conf_load_text(text, path);
        free(text);
    }
}

static void load_all(void)
{
    if (loaded) return;
    loaded = true;
    dvb_conf_load_text(dvb_builtin_conf, "built-in usb_tuners.conf");

    const char *env = getenv("HDHR_USB_TUNERS_CONF");
    if (env && *env) {
        load_file(env);
        return;
    }
    char path[1024];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) snprintf(path, sizeof(path), "%s/hdhr-tuners/usb_tuners.conf", xdg);
    else if (home && *home) snprintf(path, sizeof(path), "%s/.config/hdhr-tuners/usb_tuners.conf", home);
    else return;
    load_file(path);
}

const struct dvb_tuner_conf *dvb_conf_find(int vendor_id, int product_id)
{
    load_all();
    for (int i = 0; i < n_entries; i++)
        if (entries[i].vendor_id == vendor_id && entries[i].product_id == product_id) return &entries[i];
    return NULL;
}
