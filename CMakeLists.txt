cmake_minimum_required(VERSION 3.16)   # Qt 6 needs 3.16+

# The version shown in the window title -- change it here only
project(HDHomeRun-QUI VERSION 0.2.0 LANGUAGES C CXX)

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

set(PROJECT_SOURCES
        main.cpp
        mainwindow.cpp
        mainwindow.h
        mainwindow.ui
        # Shared L1 parser files from the TUI / RENDER (use unchanged)
        l1_detail_parser.c
        l1_detail_parser.h
        atsc3_tables.h
        l1_details.c
        l1_details.h
        # QUI's libhdhomerun implementation of the tuner calls l1_details.c needs
        tuner_qui.c
        tuner.h
        ${HDHOMERUN_SRCS}
)

if(QT_VERSION_MAJOR EQUAL 6)
    qt_add_executable(HDHomeRun-QUI
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
    )
else()
    add_executable(HDHomeRun-QUI
        ${PROJECT_SOURCES}
    )
endif()

target_compile_definitions(HDHomeRun-QUI PRIVATE QUI_VERSION="${PROJECT_VERSION}")

target_link_libraries(HDHomeRun-QUI PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
)

target_include_directories(HDHomeRun-QUI PRIVATE
    ${HDHOMERUN_INCLUDE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# System libhdhomerun (when not building it from a local libhdhomerun/ folder)
if(HDHOMERUN_LIBRARY)
    target_link_libraries(HDHomeRun-QUI PRIVATE ${HDHOMERUN_LIBRARY})
endif()

# Linux requires linking against Realtime library (rt) for clock_gettime
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(HDHomeRun-QUI PRIVATE rt)
endif()

# Windows: Winsock, adapter list and random numbers (libhdhomerun uses all
# three); and in the C++ files, keep <windows.h> lean and without min/max macros.
if(WIN32)
    target_link_libraries(HDHomeRun-QUI PRIVATE ws2_32 iphlpapi bcrypt)
    # Wide-character Windows APIs, as in Visual Studio projects: libhdhomerun's
    # registry code passes UTF-16 strings to RegOpenKeyEx and friends, which
    # newer GCC (14+) rejects as an error without this.
    target_compile_definitions(HDHomeRun-QUI PRIVATE UNICODE _UNICODE)
    # C++ files only: in libhdhomerun's C files, WIN32_LEAN_AND_MEAN would
    # stop <windows.h> including bcrypt.h, which hdhomerun_os_windows.c needs.
    target_compile_definitions(HDHomeRun-QUI PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:WIN32_LEAN_AND_MEAN>
        $<$<COMPILE_LANGUAGE:CXX>:NOMINMAX>)
endif()

# A static Qt 5 (as MXE builds for Windows) needs its plugins linked in by
# hand: the Windows platform plugin, and the native Windows style if present.
# main.cpp imports them when QUI_STATIC_QT5 is defined.
if(WIN32 AND QT_VERSION_MAJOR EQUAL 5)
    get_target_property(_qt_core_type Qt5::Core TYPE)
    if(_qt_core_type STREQUAL "STATIC_LIBRARY")
        message(STATUS "Static Qt 5: linking the Windows platform plugin")
        target_link_libraries(HDHomeRun-QUI PRIVATE Qt5::QWindowsIntegrationPlugin)
        target_compile_definitions(HDHomeRun-QUI PRIVATE QUI_STATIC_QT5)
        if(TARGET Qt5::QWindowsVistaStylePlugin)
            target_link_libraries(HDHomeRun-QUI PRIVATE Qt5::QWindowsVistaStylePlugin)
            target_compile_definitions(HDHomeRun-QUI PRIVATE QUI_IMPORT_VISTA_STYLE)
        endif()
    endif()
endif()

# The L1 parser uses pow/log10/isnan (LDM SNR math), which need libm on Unix
if(UNIX AND NOT APPLE)
    target_link_libraries(HDHomeRun-QUI PRIVATE m)
endif()

set_target_properties(HDHomeRun-QUI PROPERTIES
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

include(GNUInstallDirs)
install(TARGETS HDHomeRun-QUI
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(QT_VERSION_MAJOR EQUAL 6)
    qt_finalize_executable(HDHomeRun-QUI)
endif()
