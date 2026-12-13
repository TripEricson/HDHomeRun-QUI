/*
 * tsid_calls.cpp - call signs by TSID, from tsid_calls.conf
 *
 * Copyright (C) 2026 Mark J. Colombo
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License, version 3 or later.
 */
#include "tsid_calls.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

QString TsidCalls::path()
{
    QString env = qEnvironmentVariable("HDHR_TSID_CALLS_CONF");
    if (!env.isEmpty()) return env;
    QString cfg = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/hdhr-tuners/tsid_calls.conf";
    if (QFileInfo::exists(cfg)) return cfg;
    QString beside = QCoreApplication::applicationDirPath() + "/tsid_calls.conf";
    if (QFileInfo::exists(beside)) return beside;
    return cfg;   // where it would go
}

bool TsidCalls::load()
{
    calls.clear();
    problems.clear();
    QFile f(path());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    return load_text(QString::fromUtf8(f.readAll()), f.fileName());
}

bool TsidCalls::load_text(const QString &text, const QString &source)
{
    static const QRegularExpression separators("[\\t,=]|\\s+");
    int n = 0;
    for (QString line : text.split('\n')) {
        n++;
        int hash = line.indexOf('#');
        if (hash >= 0) line.truncate(hash);
        line = line.trimmed();
        if (line.isEmpty()) continue;
        // Tab-separated (AtscInfo's file) keeps empty columns in place;
        // otherwise any run of spaces, a comma or "=" separates
        QStringList f = line.contains('\t') ? line.split('\t')
                                            : line.split(separators, Qt::SkipEmptyParts);
        for (QString &x : f) x = x.trimmed();
        bool ok = false;
        long tsid = f.value(0).toLong(&ok, 0);
        if (!ok || tsid < 0 || tsid > 0xFFFF) {
            problems << QString("%1:%2: no TSID: %3").arg(source).arg(n).arg(line);
            continue;
        }
        QString call = f.value(1);
        if (call.isEmpty()) continue;   // AtscInfo's file has a few TSIDs with no call
        int rf = f.value(3).toInt();    // AtscInfo's RF channel column, if there
        calls[tsid].append(Entry{ call, rf });
    }
    return true;
}

QString TsidCalls::call(long tsid, int rf_channel) const
{
    auto it = calls.constFind(tsid);
    if (it == calls.constEnd() || it->isEmpty()) return QString();
    if (rf_channel > 0)
        for (const Entry &e : *it)
            if (e.rf == rf_channel) return e.call;
    return it->first().call;
}
