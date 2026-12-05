# HDHomeRun Config QUI

**Version 0.2.0**

HDHomeRun Config QUI is a graphical (Qt) version of the HDHomeRun TUI, for looking at and capturing TV signals from SiliconDust HDHomeRun tuners, with particular attention to ATSC 3.0. It was written with the help of Google Gemini and Anthropic Claude.

It runs on Linux and Windows (7 and newer), and should build on other systems that have Qt (6, or 5.15) and libhdhomerun.

## Features

**Tuners**
- Finds HDHomeRun devices on the network automatically, and can add a device by IP address for ones that discovery can't reach, such as a device on another subnet.
- Addresses added by IP are remembered and re-added after every scan. Right-click one in the device list to forget it.
- Uses the channel maps each device supports. Channel stepping and seek follow the selected map (broadcast stops at channel 36).
- On Linux, also lists USB tuners on the cxd28xx driver, such as the GT Media/Zenview HDTV Mate, as the HDHomeRun TUI does (see [USB tuners](#usb-tuners-linux)).

**Signal**
- Signal strength, signal quality and symbol quality, with dBm and dB values on models that report them.
- Network rate and target, TSID (ATSC 1.0), and for ATSC 3.0 the L1D BSID and SLT BSID side by side, highlighted if they don't match.
- The program list, with encrypted programs in red.
- ATSC 3.0 PLPs, in green when locked and red when not. Tick PLPs to choose which ones the tuner decodes.
- The L1 details: decoded L1-Basic and L1-Detail signaling, with PLP bitrates and required SNR, using the same parser as the TUI and RENDER. You can copy the L1 string or the PLP info to the clipboard.

**Viewing and captures**
- **View** plays the selected program in VLC.
- **Save** captures for the number of seconds you choose:
  - ATSC 1.0: a transport stream (`.ts`). The result reports transport, network and sequence errors.
  - ATSC 3.0: a debug capture (`.dbg`), or ALP or IPv4 PCAP (`.pcap`) on models that support them. A `.txt` file with the same name holds the PLP info, IDs, L1 details and raw L1 string, the same file the TUI saves.
- **Restart on Error** discards a capture as soon as an error is detected and starts again, until a clean capture finishes or you press Stop.
- Files are named as in the TUI, e.g. `rf33-bsid1234-p0p1-20261114-153000.pcap` or `rf33-tsid1234-20261114-153000.ts`, and saved to your Downloads folder unless you choose another with **Folder**.

## USB tuners (Linux)

USB tuners based on the Sony CXD28xx chips, such as the GT Media/Zenview HDTV Mate, need the out-of-tree cxd28xx driver with raw ALP support from [TripEricson/cxd28xx](https://github.com/TripEricson/cxd28xx), a fork of [majortom9/cxd28xx](https://github.com/majortom9/cxd28xx) that adds the `/dev/alpraw` device. See that repo's README for setup, including the udev rule. The program uses `/dev/dvb` and `/dev/alpraw`. If no such tuner is present, it simply doesn't list one.

These tuners appear at the top of the device list as `GTMedia-0` and so on, and work as in the TUI:
- Tuning, seek, signal levels (dBm and dB), the PLP list with PLP selection, and L1 details work as on an HDHomeRun.
- **Save** makes a transport stream on ATSC 1.0 and an ALP pcap on ATSC 3.0, with the same file names, details `.txt` and Restart on Error.
- There's no program list, no TSID or SLT BSID, and no **View**: the tuner doesn't report them, and ATSC 3.0 video isn't MPEG-TS.
- If another program (`alp-capture`, for example) is already tuning it, the tuner's status is shown, but it can't be tuned from here.

## Keyboard shortcuts

| Key | Action |
|---|---|
| S | Scan for devices |
| V | View in VLC |
| Space | Stop (viewing, a capture, or a seek) |
| Ctrl+Left / Ctrl+Right | Seek down / up to the next channel with a signal |
| Ctrl+Up / Ctrl+Down | Next / previous channel |

## Building

You need CMake 3.16 or newer, a C/C++ compiler, Qt 6 or Qt 5.15 (Widgets and Network), and libhdhomerun. VLC is needed only for **View**.

On Ubuntu or Debian:

```bash
sudo apt install build-essential cmake qt6-base-dev vlc
```

libhdhomerun is SiliconDust's library and isn't included here. Either install your distribution's package:

```bash
sudo apt install libhdhomerun-dev
```

or clone it into the project folder, where it is built along with the program (this takes priority over the package if both are present):

```bash
git clone https://github.com/Silicondust/libhdhomerun.git
```

Then build and run:

```bash
cmake -S . -B build
cmake --build build -j"$(nproc)"
./build/HDHomeRun-QUI
```

If both Qt 6 and Qt 5 are installed, Qt 6 is used. To build with Qt 5.15 instead (`sudo apt install qtbase5-dev`), add `-DQUI_QT_VERSION=5` to the first `cmake` command.

## Building for Windows (7 and newer)

Windows builds use Qt 5.15, the last Qt that runs on Windows 7, and are cross-compiled on Linux with [MXE](https://mxe.cc). MXE builds a static Qt, so the result is a single `HDHomeRun-QUI.exe` with nothing else to install.

**1. Set up MXE (once).** Install the packages listed in MXE's [requirements](https://mxe.cc/#requirements) for your distribution, then:

```bash
git clone https://github.com/mxe/mxe.git ~/mxe
cd ~/mxe
make MXE_TARGETS=x86_64-w64-mingw32.static cmake qtbase -j"$(nproc)" JOBS="$(nproc)"
```

This downloads and builds Qt and its dependencies, and takes a few hours the first time. For 32-bit Windows, use `i686-w64-mingw32.static` here and below.

**2. Build.** libhdhomerun has to be cloned into the project folder (see above). Then, from the project folder:

```bash
export PATH="$HOME/mxe/usr/bin:$PATH"
x86_64-w64-mingw32.static-cmake -S . -B build-win
cmake --build build-win -j"$(nproc)"
```

The program is `build-win/HDHomeRun-QUI.exe`.

**On Windows:**
- The first scan, View or capture makes Windows Firewall ask whether to allow the program on the network. Allow it on private networks, or it won't find tuners or receive video.
- **View** looks for VLC in its usual install folder. If it isn't there, you'll be asked where `vlc.exe` is, once.

## Source layout

- `main.cpp`, `mainwindow.*` — the QUI's window.
- `core/` — **hdhr_core**, the code that doesn't depend on the window, built as a library so other tools can share it: status polling, channel maps, device discovery, and captures (ATSC 1.0 transport streams and ATSC 3.0 DBG/PCAP, with the TUI's file names, the details `.txt` and Restart on Error). It also holds the files shared with the TUI: the L1 parser (also used by RENDER) and the TUI's tuner layer, which handles USB tuners. `tuner_qui.c` is the QUI's HDHomeRun backend for that layer, since the TUI's own uses POSIX sockets and doesn't build on Windows; `tuner_cxd28xx_none.c` stands in for the USB backend on systems other than Linux.

## Settings

The save folder, remembered IP addresses and VLC location are stored with Qt's settings: in `~/.config/HDHomeRunQUI/Config.conf` on Linux, and in the registry under `HKEY_CURRENT_USER\Software\HDHomeRunQUI\Config` on Windows.

## Credits

- Mark J. Colombo of RabbitEars.info
- [libhdhomerun](https://github.com/Silicondust/libhdhomerun) by SiliconDust (LGPL 2.1)
- The L1 parser and PLP bitrate calculation follow `l1dump.c` from [dtv-utils](https://github.com/drmpeg/dtv-utils) by Ron Economos, and `atsc3_tables.h` is copied from its `l1dump.h` (GPLv3)
- Written with the help of Google Gemini and Anthropic Claude

`core/l1_detail_parser.c/.h`, `core/l1_details.c/.h` and `core/atsc3_tables.h` are shared with the HDHomeRun TUI and RENDER, and `core/tuner.c/.h`, `core/tuner_cxd28xx.c` and `core/alp_raw.h` with the TUI; all are used here unchanged.

## License

GNU General Public License v3.0 or later. See [LICENSE](LICENSE).
