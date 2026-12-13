/*
 * main.cpp
 *
 * Entry point for HDHomeRun QUI, a Qt graphical version of the HDHomeRun TUI.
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

#include "mainwindow.h"

#ifndef QUI_VERSION
#define QUI_VERSION "dev"   // normally set by CMakeLists.txt
#endif

#include <QApplication>
#include <QIcon>
#include <QLocale>
#include <QTranslator>

// A static Qt 5 build (as made by MXE for Windows) has to name the plugins it
// links in: the Windows platform plugin, and the native Windows style.
#ifdef QUI_STATIC_QT5
#include <QtPlugin>
Q_IMPORT_PLUGIN(QWindowsIntegrationPlugin)
#ifdef QUI_IMPORT_VISTA_STYLE
Q_IMPORT_PLUGIN(QWindowsVistaStylePlugin)
#endif
#endif

int main(int argc, char *argv[])
{
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Qt 6 scales for high-DPI screens by itself; Qt 5 has to be asked,
    // before the QApplication is created.
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
    QApplication a(argc, argv);
#ifdef _WIN32
    // libhdhomerun talks to the network through Winsock directly, and on
    // Windows each program has to start Winsock itself (hdhomerun_config does
    // the same). Without this, discovery silently finds nothing.
    WSADATA wsa_data;
    WSAStartup(MAKEWORD(2, 2), &wsa_data);
#endif
    QApplication::setApplicationName("HDHomeRun Config QUI");
    QApplication::setApplicationVersion(QUI_VERSION);
    // The icon: built in for the window, and the installed .desktop file's
    // name, which is how Wayland desktops find it for the taskbar
    QIcon icon;
    for (int size : { 16, 24, 32, 48, 64, 128, 256 })
        icon.addFile(QString(":/icons/hdhomerun-qui-%1.png").arg(size), QSize(size, size));
    QApplication::setWindowIcon(icon);
    QGuiApplication::setDesktopFileName("hdhomerun-qui");

    QTranslator translator;
    const QStringList uiLanguages = QLocale::system().uiLanguages();
    for (const QString &locale : uiLanguages) {
        const QString baseName = "HDHomeRun-QUI_" + QLocale(locale).name();
        if (translator.load(":/i18n/" + baseName)) {
            a.installTranslator(&translator);
            break;
        }
    }
    MainWindow w;
    w.show();
    return a.exec();
}
