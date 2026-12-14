# HDHomeRun Config QUI

**Version 0.3.1**

HDHomeRun Config QUI is a graphical (Qt) version of the HDHomeRun TUI, for looking at and capturing TV signals from SiliconDust HDHomeRun tuners, with particular attention to ATSC 3.0. It was written with the help of Google Gemini and Anthropic Claude.

It runs on Linux and Windows (7 and newer), and should build on other systems that have Qt (6, or 5.15) and libhdhomerun.

## Features

**Tuners**
- Finds HDHomeRun devices on the network automatically, and can add a device by IP address for ones that discovery can't reach, such as a device on another subnet.
- Addresses added by IP are remembered and re-added after every scan. Right-click one in the device list to forget it.
- Uses the channel maps each device supports. Channel stepping and seek follow the selected map (broadcast stops at channel 36).
- **Standard** beside the channel: Auto finds ATSC 1.0 or 3.0 as usual; ATSC 1.0 or ATSC 3.0 tunes the channel as that, skipping the search (useful for a station that's slow to lock). It's kept for each channel until the program closes or the channel map changes; seek uses it too.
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

## QUI Collector

The project also builds **QUI Collector** (`QUICollector`), a second program for capturing many channels in one go. It saves a full transport stream for ATSC 1.0, and an ALP PCAP (or `.dbg`) with the details `.txt` for ATSC 3.0, with the QUI's file names, ready to analyse afterwards with other software.

- Choose the tuner at the top (the drop-down is greyed out when there's only one), and refresh the list with the button beside it.
- Click channels to select them, then press **Scan** (Z). Each selected channel is tuned, captured with Restart on Error, and unselected when it's done; channels selected during the scan are picked up in channel order. The channel being captured (or metered) is highlighted: orange when it's also selected, pale yellow when it isn't. **Stop** (Esc) stops the scan and leaves the rest selected. When a scan ends, the tuner stays on the last channel, which stays active and metered; when nothing is being scanned, **Stop** (Esc) stops the metering.
- When not scanning, clicking a channel also tunes to it: the meters and that row's signal columns follow it, and the row keeps the last reading when you move on. When the tuner gives them (HDHomeRun DEV models, and USB tuners whose drivers report them), the meters show the dBm and dB next to the percentages, and so do the tooltips of a row's Sig Str and Sig Qual. The Up and Down arrow keys move to the next or previous channel and meter it (Left and Right jump between the columns), without changing which channels are selected; Space selects or unselects the metered channel. Right-click a channel (or any of the selected ones, to set them all) to tune it as **ATSC 1.0** or **ATSC 3.0** instead of searching for either: its RF Ch cell turns green for 3.0 and lavender for 1.0, and scans and metering then tune that standard directly. **Auto** goes back to searching. These choices aren't saved, since the stations change with where you are.
- **PAT Scan** (Enter) goes through the selected channels without capturing: it tunes each one and reads its TSID, call sign and programs (point at the Programs count for the list). It waits for the stream info to settle, up to 10 seconds per channel. It leaves the selection alone, so a capture scan (Z) of the same channels can follow. A capture scan fills in the same columns. They come from the tuner's stream info: on an HDHomeRun for both standards, and on USB tuners for ATSC 1.0 only, for now. On ATSC 3.0 the TSID column shows the SLT's BSID. A PAT scan doesn't change the Progress bar, which is for capture scans. Choosing another tuner clears the channel list.
- The call sign comes from `tsid_calls.conf`, matched by TSID; a TSID that isn't in it leaves Call blank. Put the file in `~/.config/hdhr-tuners/` on Linux, `%LOCALAPPDATA%\hdhr-tuners\` on Windows, or next to the program (or name it with `HDHR_TSID_CALLS_CONF`). It's read again at the start of each scan. One entry per line, the TSID in decimal or hex, then the call sign; `#` starts a comment:

  ```
  2071   WRIC-TV
  0x0819 WTVR-TV
  ```

  AtscInfo's `tsid_calls.conf` works as it is: it's tab-separated, with the virtual channel, RF channel, state and city after the call. Those columns are ignored, except that when several entries share a TSID, the one on the scanned RF channel is used. An ATSC 3.0 BSID is meant to be the station's 1.0 TSID minus one, so for 3.0 the BSID plus one is looked up first, then the BSID itself.
- ATSC 3.0 captures take every PLP the tuner can decode at once (up to 4). Before capturing, the signal must stay locked, with the PLPs decoding, for 2 seconds; some combinations lock and drop again a couple of times a second, and never do. With the default setting it then tries again without PLP 16, if that was one of them. A channel saved without some of its PLPs (PLP 16 left out, or more than 4 PLPs) is marked in pink, and its status says which are missing. Channels whose PLPs wouldn't lock, and captures that gave up, are marked in the same pink. PLP 16 itself isn't waited for, since a low-bitrate PLP can take a while to show as locked: if the rest hold steady, the capture includes it.
- **Settings**: capture length, save folder, the channels to list (e.g. `2-36`, or `2-36,38-51` elsewhere), ATSC 3.0 format and PLPs, Restart on Error, how many tries a channel gets before the scan moves on, and how long to wait for a lock.

## USB tuners (Linux)

### HDTV Mate and other CXD28xx tuners (ATSC 1.0 and 3.0)

USB tuners based on the Sony CXD28xx chips, such as the GT Media/Zenview HDTV Mate, need the out-of-tree cxd28xx driver with raw ALP support from [TripEricson/cxd28xx](https://github.com/TripEricson/cxd28xx), a fork of [majortom9/cxd28xx](https://github.com/majortom9/cxd28xx) that adds the `/dev/alpraw` device. See that repo's README for setup, including the udev rule. The program uses `/dev/dvb` and `/dev/alpraw`. If no such tuner is present, it simply doesn't list one.

These tuners appear at the top of the device list as `GTMedia-0` and so on, and work as in the TUI:
- Tuning, seek, signal levels (dBm and dB), the PLP list with PLP selection, and L1 details work as on an HDHomeRun.
- **Save** makes a transport stream on ATSC 1.0 and an ALP pcap on ATSC 3.0, with the same file names, details `.txt` and Restart on Error.
- There's no program list, no TSID or SLT BSID, and no **View**: the tuner doesn't report them, and ATSC 3.0 video isn't MPEG-TS.
- If another program (`alp-capture`, for example) is already tuning it, the tuner's status is shown, but it can't be tuned from here.

### Other USB tuners (ATSC 1.0)

Any other ATSC tuner with a standard Linux DVB driver (`/dev/dvb/adapterN` with 8VSB support, such as the Hauppauge HVR-955Q, HVR-850/950 or AVerMedia A868) is listed as `DVB-0` and so on, by its adapter number. Both programs tune it, show its signal levels and save transport streams with Restart on Error, the same as on an HDHomeRun. It doesn't do ATSC 3.0, and it has no **View**.

Each driver reports signal strength and SNR in its own units, so the programs convert them to percentages using `usb_tuners.conf`, in AtscInfo's `tuner_devices.conf` format. The file is built into the programs, with John Marvin's calibrations for the tuners above. Add or change entries in `~/.config/hdhr-tuners/usb_tuners.conf` (or the file named by `HDHR_USB_TUNERS_CONF`):
- An entry is a `Description`, then `VendorID` and `ProductID` (from `lsusb`), then `Linux SignalScale` and `Linux SnrScale` formulas that use `ss` or `snr`. A formula can use `+ - * /`, brackets, `min`, `max`, `minmax(v,lo,hi)` and `map(v,lo,hi,a,b)` (`a` when `lo <= v <= hi`, otherwise `b`). The result is rounded and kept within 0-100.
- `Linux ForceV3 = 1` uses the older DVB API's values. `Linux OpenDelay = N` waits N ms after opening the tuner.
- An entry in your file replaces the built-in one with the same IDs. You can copy entries from AtscInfo's file as they are: the programs read only `Linux` lines and skip the rest.
- A tuner that isn't in the file still works, but its percentages are estimates. Its tooltip says so.
- To calibrate, run from a terminal with `HDHR_TUNER_DEBUG=1` to print the raw values the driver reports. This also prints each transport, sequence or network error a capture sees.

On ATSC 1.0, every USB tuner (the HDTV Mate too) reads the TSID and programs from the stream's PAT and PSIP virtual channel table, so saved files are named with the real TSID and the program list fills in, as on an HDHomeRun. Every PAT entry is listed; ones the PSIP doesn't describe show as `0`.

Symbol quality comes from the count of uncorrected blocks (any rise counts as errors), not from BER, which is measured before error correction.

## Keyboard shortcuts

| Key | Action |
|---|---|
| S | Scan for devices |
| V | View in VLC |
| Space | Stop (viewing, a capture, or a seek) |
| Ctrl+Left / Ctrl+Right | Seek down / up to the next channel with a signal |
| Ctrl+Up / Ctrl+Down | Next / previous channel |
| Ctrl+0 / Ctrl+1 / Ctrl+3 | Tune this channel as Auto / ATSC 1.0 / ATSC 3.0 |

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

QUI Collector is built alongside it, as `build/QUICollector` (`QUICollector.exe` on Windows).

To add both programs to your desktop's menu, with their icons:

```bash
sudo cmake --install build                    # or, just for you:
cmake --install build --prefix ~/.local
```

On KDE and GNOME under Wayland, a window's taskbar icon comes from its installed `.desktop` file. Until the programs are installed, they show a generic icon there (the window itself has the right one).

If both Qt 6 and Qt 5 are installed, Qt 6 is used. To build with Qt 5.15 instead (`sudo apt install qtbase5-dev`), add `-DQUI_QT_VERSION=5` to the first `cmake` command.

## Building for Windows (7 and newer)

Windows builds use Qt 5.15, the last Qt that runs on Windows 7, and are cross-compiled on Linux with [MXE](https://mxe.cc). MXE builds a static Qt, so the result is a single `HDHomeRun-QUI.exe` (and `QUICollector.exe`), each with its icon built in, with nothing else to install.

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

The programs are `build-win/HDHomeRun-QUI.exe` and `build-win/QUICollector.exe`.

**On Windows:**
- The first scan, View or capture makes Windows Firewall ask whether to allow the program on the network. Allow it on private networks, or it won't find tuners or receive video.
- **View** looks for VLC in its usual install folder. If it isn't there, you'll be asked where `vlc.exe` is, once.

## Source layout

- `main.cpp`, `mainwindow.*` — the QUI's window.
- `collector/` — QUI Collector's window and settings.
- `icons/` — both programs' icons (SVG originals, the PNG sizes and Windows `.ico` files made from them) and their `.desktop` files.
- `core/` — **hdhr_core**, the code that doesn't depend on the window, built as a library so other tools can share it: status polling, channel maps, device discovery, and captures (ATSC 1.0 transport streams and ATSC 3.0 DBG/PCAP, with the TUI's file names, the details `.txt` and Restart on Error). It also holds the files shared with the TUI: the L1 parser (also used by RENDER) and the TUI's tuner layer, which handles USB tuners. `tuner_qui.c` is the QUI's HDHomeRun backend for that layer, since the TUI's own uses POSIX sockets and doesn't build on Windows; `tuner_cxd28xx.c` handles CXD28xx USB tuners and `tuner_dvb.c` other Linux DVB tuners, with `tuner_dvb_conf.c` reading `usb_tuners.conf` (`tuner_dvb_builtin.h` is the same file as a C string, built in; keep the two the same). `ts_psi.c` reads the PAT and PSIP for both USB backends' ATSC 1.0 program lists. `tuner_usb_none.c` stands in for the USB backends on systems other than Linux.

## Settings

The save folder, remembered IP addresses and VLC location are stored with Qt's settings: in `~/.config/HDHomeRunQUI/Config.conf` on Linux, and in the registry under `HKEY_CURRENT_USER\Software\HDHomeRunQUI\Config` on Windows. QUI Collector's are beside them, under `QUICollector` (settings saved by the earlier "Bulk Collector" previews are carried over on first run).

## Credits

- Mark J. Colombo of RabbitEars.info
- [libhdhomerun](https://github.com/Silicondust/libhdhomerun) by SiliconDust (LGPL 2.1)
- The L1 parser and PLP bitrate calculation follow `l1dump.c` from [dtv-utils](https://github.com/drmpeg/dtv-utils) by Ron Economos, and `atsc3_tables.h` is copied from its `l1dump.h` (GPLv3)
- Written with the help of Google Gemini and Anthropic Claude

`core/l1_detail_parser.c/.h`, `core/l1_details.c/.h` and `core/atsc3_tables.h` are shared with the HDHomeRun TUI and RENDER, and `core/tuner.c/.h`, `core/tuner_cxd28xx.c` and `core/alp_raw.h` with the TUI; all are used here unchanged.

## License

GNU General Public License v3.0 or later. See [LICENSE](LICENSE).
