/*
 * main.cpp (QUI Collector)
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

#include "collector_window.h"

#ifndef QUI_VERSION
#define QUI_VERSION "dev"   // normally set by CMakeLists.txt
#endif

#include <QApplication>
#include <QIcon>
#include <QSettings>

// A static Qt 5 build (as made by MXE for Windows) has to name its plugins
#ifdef QUI_STATIC_QT5
#include <QtPlugin>
Q_IMPORT_PLUGIN(QWindowsIntegrationPlugin)
#ifdef QUI_IMPORT_VISTA_STYLE
Q_IMPORT_PLUGIN(QWindowsVistaStylePlugin)
#endif
#endif

// Settings were saved under "BulkCollector" before the program was renamed
// QUI Collector (0.3.0 previews): copy them across once, so nothing is lost
static void carry_over_old_settings()
{
    QSettings now("HDHomeRunQUI", "QUICollector");
    if (now.value("settings_carried_over").toBool() || !now.allKeys().isEmpty()) return;
    QSettings old("HDHomeRunQUI", "BulkCollector");
    for (const QString &key : old.allKeys()) now.setValue(key, old.value(key));
    now.setValue("settings_carried_over", true);
}

int main(int argc, char *argv[])
{
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
    QApplication a(argc, argv);
#ifdef _WIN32
    // libhdhomerun needs Winsock started (see the QUI's main.cpp)
    WSADATA wsa_data;
    WSAStartup(MAKEWORD(2, 2), &wsa_data);
#endif
    QApplication::setApplicationName("QUI Collector");
    QApplication::setApplicationVersion(QUI_VERSION);
    QIcon icon;
    for (int size : { 16, 24, 32, 48, 64, 128, 256 })
        icon.addFile(QString(":/icons/qui-collector-%1.png").arg(size), QSize(size, size));
    QApplication::setWindowIcon(icon);
    QGuiApplication::setDesktopFileName("qui-collector");
    carry_over_old_settings();

    CollectorWindow w;
    w.show();
    return a.exec();
}
