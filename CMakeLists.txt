cmake_minimum_required(VERSION 3.16)   # Qt 6 needs 3.16+

# The version shown in the window title -- change it here only
project(HDHomeRun-QUI VERSION 0.3.1 LANGUAGES C CXX)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Qt 6, or Qt 5.15 (the last Qt that runs on Windows 7). Qt 6 is used if both
# are installed; to pick one, run cmake with -DQUI_QT_VERSION=5 (or 6).
set(QUI_QT_VERSION "" CACHE STRING "Qt major version to build with (5 or 6); empty = Qt 6 if available")
if(QUI_QT_VERSION)
    find_package(Qt${QUI_QT_VERSION} REQUIRED COMPONENTS Widgets Network)
    set(QT_VERSION_MAJOR ${QUI_QT_VERSION})
else()
    find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Network)
    find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Network)
endif()
if(Qt${QT_VERSION_MAJOR}Widgets_VERSION VERSION_LESS 5.15)
    message(FATAL_ERROR "Qt 5.15 or newer is required (found ${Qt${QT_VERSION_MAJOR}Widgets_VERSION})")
endif()
message(STATUS "Building with Qt ${Qt${QT_VERSION_MAJOR}Widgets_VERSION}")

# --- LIBHDHOMERUN ---
# libhdhomerun is SiliconDust's library and isn't part of this repository.
# Either:
#   1. clone it into this folder (built from source along with the program):
#        git clone https://github.com/Silicondust/libhdhomerun.git
#   2. or install your distribution's package, e.g. on Ubuntu/Debian:
#        sudo apt install libhdhomerun-dev
# A local libhdhomerun/ folder takes priority if both are present.
set(HDHOMERUN_LOCAL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libhdhomerun")
set(HDHOMERUN_SRCS "")

if(EXISTS "${HDHOMERUN_LOCAL_DIR}/hdhomerun_device.c")
    message(STATUS "libhdhomerun: building from ${HDHOMERUN_LOCAL_DIR}")
    # Listed explicitly: each OS gets its own OS and socket layer
    set(HDHOMERUN_SRCS
        libhdhomerun/hdhomerun_channels.c
        libhdhomerun/hdhomerun_channelscan.c
        libhdhomerun/hdhomerun_control.c
        libhdhomerun/hdhomerun_debug.c
        libhdhomerun/hdhomerun_device.c
        libhdhomerun/hdhomerun_device_selector.c
        libhdhomerun/hdhomerun_discover.c
        libhdhomerun/hdhomerun_pkt.c
        libhdhomerun/hdhomerun_sock.c
        libhdhomerun/hdhomerun_video.c
    )
    if(WIN32)
        list(APPEND HDHOMERUN_SRCS
            libhdhomerun/hdhomerun_os_windows.c
            libhdhomerun/hdhomerun_sock_windows.c)
    else()
        list(APPEND HDHOMERUN_SRCS
            libhdhomerun/hdhomerun_os_posix.c
            libhdhomerun/hdhomerun_sock_posix.c)
        # Network interface detection (matches logic in the TUI Makefile)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            list(APPEND HDHOMERUN_SRCS libhdhomerun/hdhomerun_sock_netlink.c)
        else()
            # macOS / BSD / others use getifaddrs
            list(APPEND HDHOMERUN_SRCS libhdhomerun/hdhomerun_sock_getifaddrs.c)
        endif()
    endif()
    set(HDHOMERUN_INCLUDE_DIR "${HDHOMERUN_LOCAL_DIR}")
    set(HDHOMERUN_LIBRARY "")
elseif(WIN32)
    message(FATAL_ERROR
        "libhdhomerun not found. For Windows builds, clone it into this folder:\n"
        "    git clone https://github.com/Silicondust/libhdhomerun.git\n"
        "then run cmake again.")
else()
    find_path(HDHOMERUN_INCLUDE_DIR hdhomerun.h PATH_SUFFIXES libhdhomerun)
    find_library(HDHOMERUN_LIBRARY hdhomerun)
    if(NOT HDHOMERUN_INCLUDE_DIR OR NOT HDHOMERUN_LIBRARY)
        message(FATAL_ERROR
            "libhdhomerun not found. Either clone it into this folder:\n"
            "    git clone https://github.com/Silicondust/libhdhomerun.git\n"
            "or install your distribution's package (Ubuntu/Debian: sudo apt install libhdhomerun-dev),\n"
            "then run cmake again.")
    endif()
    message(STATUS "libhdhomerun: using system library ${HDHOMERUN_LIBRARY}")
endif()

# --- hdhr_core ---
# The code shared by the HDHomeRun Qt tools, with no UI in it: status
# polling, channel maps, device discovery, captures (ATSC 1.0 TS and ATSC 3.0
# DBG/PCAP with restarts), the shared TUI/RENDER L1 parser, the TUI's tuner
# layer (USB tuners), and libhdhomerun itself when it's built from a local clone.
add_library(hdhr_core STATIC
        core/hdhr_common.cpp
        core/hdhr_common.h
        core/status_poller.cpp
        core/status_poller.h
        core/channel_map.cpp
        core/channel_map.h
        core/discovery.cpp
        core/discovery.h
        core/capture_session.cpp
        core/capture_session.h
        core/tsid_calls.cpp
        core/tsid_calls.h
        # Shared L1 parser files from the TUI / RENDER (use unchanged)
        core/l1_detail_parser.c
        core/l1_detail_parser.h
        core/atsc3_tables.h
        core/l1_details.c
        core/l1_details.h
        # The TUI's tuner layer (use unchanged), for USB tuners and for
        # l1_details.c; tuner_qui.c is the QUI's HDHomeRun backend for it
        core/tuner.c
        core/tuner.h
        core/tuner_qui.c
        ${HDHOMERUN_SRCS}
)

# USB tuners are Linux only: tuner_cxd28xx.c (the HDTV Mate and other
# cxd28xx tuners) and tuner_dvb.c (ATSC 1.0 tuners on standard DVB drivers)
# are the TUI's backends for them (use unchanged); elsewhere stand-ins that
# find none.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(hdhr_core PRIVATE
        core/tuner_cxd28xx.c core/alp_raw.h
        # Other USB ATSC 1.0 tuners (standard DVB drivers), with signal
        # scaling from usb_tuners.conf (built in as tuner_dvb_builtin.h)
        core/tuner_dvb.c core/tuner_dvb_conf.c core/tuner_dvb_conf.h core/tuner_dvb_builtin.h
        # ATSC 1.0 TSID and programs for both USB backends, from the PAT and VCT
        core/ts_psi.c core/ts_psi.h)
else()
    target_sources(hdhr_core PRIVATE core/tuner_usb_none.c)
endif()

target_include_directories(hdhr_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${HDHOMERUN_INCLUDE_DIR}
)

target_link_libraries(hdhr_core PUBLIC
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Network
)

# System libhdhomerun (when not building it from a local libhdhomerun/ folder)
if(HDHOMERUN_LIBRARY)
    target_link_libraries(hdhr_core PUBLIC ${HDHOMERUN_LIBRARY})
endif()

# Linux requires linking against Realtime library (rt) for clock_gettime
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(hdhr_core PUBLIC rt)
endif()

# The L1 parser uses pow/log10/isnan (LDM SNR math), which need libm on Unix
if(UNIX AND NOT APPLE)
    target_link_libraries(hdhr_core PUBLIC m)
endif()

# Windows: Winsock, adapter list and random numbers (libhdhomerun uses all
# three); and in the C++ files, keep <windows.h> lean and without min/max
# macros. PUBLIC, so every program built on hdhr_core gets the same settings.
if(WIN32)
    target_link_libraries(hdhr_core PUBLIC ws2_32 iphlpapi bcrypt)
    # Wide-character Windows APIs, as in Visual Studio projects: libhdhomerun's
    # registry code passes UTF-16 strings to RegOpenKeyEx and friends, which
    # newer GCC (14+) rejects as an error without this.
    target_compile_definitions(hdhr_core PUBLIC UNICODE _UNICODE)
    # C++ files only: in libhdhomerun's C files, WIN32_LEAN_AND_MEAN would
    # stop <windows.h> including bcrypt.h, which hdhomerun_os_windows.c needs.
    target_compile_definitions(hdhr_core PUBLIC
        $<$<COMPILE_LANGUAGE:CXX>:WIN32_LEAN_AND_MEAN>
        $<$<COMPILE_LANGUAGE:CXX>:NOMINMAX>)
endif()

# --- The programs ---
# Settings every program here shares: the version, hdhr_core and Qt Widgets,
# the plugins a static Qt 5 (as MXE builds for Windows) has to link in by
# hand (main.cpp imports them when QUI_STATIC_QT5 is defined), and a GUI
# program on Windows and macOS.
function(qui_program target)
    if(QT_VERSION_MAJOR EQUAL 6)
        qt_add_executable(${target} MANUAL_FINALIZATION ${ARGN})
    else()
        add_executable(${target} ${ARGN})
    endif()
    target_compile_definitions(${target} PRIVATE QUI_VERSION="${PROJECT_VERSION}")
    target_link_libraries(${target} PRIVATE hdhr_core Qt${QT_VERSION_MAJOR}::Widgets)
    if(WIN32 AND QT_VERSION_MAJOR EQUAL 5)
        get_target_property(_qt_core_type Qt5::Core TYPE)
        if(_qt_core_type STREQUAL "STATIC_LIBRARY")
            message(STATUS "Static Qt 5: linking the Windows platform plugin into ${target}")
            target_link_libraries(${target} PRIVATE Qt5::QWindowsIntegrationPlugin)
            target_compile_definitions(${target} PRIVATE QUI_STATIC_QT5)
            if(TARGET Qt5::QWindowsVistaStylePlugin)
                target_link_libraries(${target} PRIVATE Qt5::QWindowsVistaStylePlugin)
                target_compile_definitions(${target} PRIVATE QUI_IMPORT_VISTA_STYLE)
            endif()
        endif()
    endif()
    set_target_properties(${target} PROPERTIES
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
        MACOSX_BUNDLE TRUE
        WIN32_EXECUTABLE TRUE
    )
    if(QT_VERSION_MAJOR EQUAL 6)
        qt_finalize_executable(${target})
    endif()
endfunction()

# HDHomeRun-QUI: one tuner, looked at and captured by hand
# Window icons (both programs), and on Windows the .exe icon
set(QUI_ICONS icons/icons.qrc)
if(WIN32)
    set(QUI_EXE_ICON icons/hdhomerun-qui.rc)
    set(COLLECTOR_EXE_ICON icons/qui-collector.rc)
endif()

qui_program(HDHomeRun-QUI
        main.cpp
        mainwindow.cpp
        mainwindow.h
        mainwindow.ui
        ${QUI_ICONS}
        ${QUI_EXE_ICON}
)
target_include_directories(HDHomeRun-QUI PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# QUI Collector: captures a list of channels in turn
qui_program(QUICollector
        collector/main.cpp
        collector/collector_window.cpp
        collector/collector_window.h
        collector/collector_settings.cpp
        collector/collector_settings.h
        ${QUI_ICONS}
        ${COLLECTOR_EXE_ICON}
)
include(GNUInstallDirs)
install(TARGETS HDHomeRun-QUI QUICollector
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
# Linux desktops: menu entries and icons. KDE and GNOME on Wayland find a
# window's icon through its .desktop file, so without these they show a
# generic one.
if(UNIX AND NOT APPLE)
    foreach(app hdhomerun-qui qui-collector)
        install(FILES icons/${app}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
        install(FILES icons/${app}.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
        foreach(size 16 24 32 48 64 128 256)
            install(FILES icons/${app}-${size}.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
                    RENAME ${app}.png)
        endforeach()
    endforeach()
endif()
