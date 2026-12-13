/*
 * tsid_calls.h - call signs by TSID, from tsid_calls.conf
 *
 * Copyright (C) 2026 Mark J. Colombo
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License, version 3 or later.
 */
#ifndef TSID_CALLS_H
#define TSID_CALLS_H

#include <QHash>
#include <QString>
#include <QStringList>

// One entry per line: a TSID (decimal, or hex with 0x) and a call sign,
// separated by tabs, spaces, a comma or "=". "#" starts a comment.
//
//   2071   WRIC-TV
//   0x0819 WTVR-TV
//
// AtscInfo's tsid_calls.conf works as it is: its lines are tab-separated,
//   TSID  CALL  virtual-channel  RF-channel  state  "CITY"
// and the columns after the call are ignored, except that the RF channel
// picks between entries that share a TSID. ATSC 3.0 BSIDs are looked up in
// the same table.
class TsidCalls
{
public:
    // The file used: $HDHR_TSID_CALLS_CONF, else hdhr-tuners/tsid_calls.conf
    // in the user's config folder (~/.config on Linux, AppData\Local on
    // Windows), else tsid_calls.conf next to the program.
    static QString path();
    // Reads it again (picks up edits); false if there's no file
    bool load();
    bool load_text(const QString &text, const QString &source);
    // The call for this TSID; when several entries have it, the one on this
    // RF channel (if known), else the first
    QString call(long tsid, int rf_channel = 0) const;
    int size() const { return calls.size(); }
    QStringList problems;   // lines that couldn't be read, for the log

private:
    struct Entry { QString call; int rf; };
    QHash<long, QList<Entry>> calls;
};

#endif // TSID_CALLS_H
