/*
 * ts_psi.h - TSID and programs of an ATSC 1.0 transport stream, from the
 * PAT and PSIP virtual channel table, for USB tuners on Linux DVB drivers
 *
 * Copyright (C) 2026 Mark J. Colombo
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License, version 3 or later.
 *
 * Section filters on /dev/dvb/adapterN/demux0 (PID 0 for the PAT, 0x1FFB
 * for the TVCT/CVCT) collect the tables as the tuner receives them; they
 * run alongside a capture without disturbing it. The result is in the
 * HDHomeRun's streaminfo format, so everything downstream treats USB and
 * network tuners the same:
 *
 *   3: 8.1 WRIC-HD
 *   4: 8.2 Bounce (encrypted)
 *   5: 0
 *   tsid=0x0817
 *
 * Every PAT entry is listed (except program 0, the network PID); those the
 * VCT doesn't describe show as "0".
 */
#ifndef TS_PSI_H
#define TS_PSI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ts_psi;

// key: what the tables belong to (the tuned channel); when it changes,
// what was collected is dropped and the filters restart
struct ts_psi *ts_psi_open(int adapter, const char *key);
void ts_psi_close(struct ts_psi *p);
const char *ts_psi_key(const struct ts_psi *p);

// Reads whatever sections have arrived. Returns the streaminfo text once a
// PAT has been seen, else NULL. The text stays valid until the next call.
const char *ts_psi_streaminfo(struct ts_psi *p);

// Parsing, separately, for tests. Each takes one whole section (with CRC)
// and returns 0 if it was used, -1 if it was rejected.
int ts_psi_take_section(struct ts_psi *p, const uint8_t *sec, size_t len);
struct ts_psi *ts_psi_new(void);   // no device: feed it sections by hand
uint32_t ts_psi_crc32(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif // TS_PSI_H
