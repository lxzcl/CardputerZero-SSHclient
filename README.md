# CardputerZero SSH Client

[中文文档](./README.zh-CN.md)

A lightweight SSH terminal client for M5Cardputer / M5Cardputer-ADV. The firmware connects to a remote host over ESP32 WiFi, opens an interactive shell with `libssh`, and renders a compact ANSI terminal on the Cardputer display.

![Running htop on Cardputer](./DSC00373.JPG)

![Normal shell display on Cardputer](./DSC00374.JPG)

## Features

- WiFi + SSH password login
- Interactive remote shell
- PTY size calculated from the display character grid
- ANSI CSI terminal sequence handling
- 16-color, 256-color, and partial true color mapping
- UTF-8, CJK double-width character, and box drawing character handling
- Dirty-cell redraw and blinking cursor to reduce full-screen refreshes
- Fn arrow keys, Fn+number F1-F12, Ctrl chords, Alt prefix, Tab, Shift+Tab, Backspace, and ESC
- Optional WiFi / SSH credential storage on SD card

## Hardware And Software

Hardware:

- M5Stack Cardputer or M5Cardputer-ADV
- USB-C data cable
- Optional microSD card for saving connection settings

Software:

- Arduino IDE 2.x
- M5Stack ESP32 board package
- `M5Cardputer` Arduino library
- `LibSSH-ESP32` Arduino library

For the full installation and upload flow, see [docs/UPLOAD_GUIDE.md](./docs/UPLOAD_GUIDE.md).

## Quick Start

```bash
git clone https://github.com/lxzcl/CardputerZero-SSHclient.git
cd CardputerZero-SSHclient
```

Open `CardputerZero-SSHclient.ino` in Arduino IDE, select the `M5Cardputer` board and the correct serial port, then click Upload.

On first boot, the device asks for:

1. Whether to load saved WiFi settings
2. WiFi SSID
3. WiFi password
4. Whether to save WiFi settings to SD card
5. Whether to load saved SSH settings
6. SSH host
7. SSH user
8. SSH password
9. Whether to save SSH settings to SD card

After the connection succeeds, the device enters the remote shell.

## Key Mapping

| Input | Sent to remote |
| --- | --- |
| Normal characters | Matching character bytes |
| Enter | `CR` |
| Del / Backspace | `DEL` |
| Tab | `TAB` |
| Shift + Tab | `ESC [ Z` |
| Ctrl + letter | Control character, for example Ctrl+C |
| Alt + character | `ESC` prefix + character |
| Fn + arrow keys | Arrow key sequences |
| Fn + numbers / function layer | F1-F12 |
| Fn + ` / ~ | `ESC` |
| Fn + Del | Delete |

## SD Card Files

If you choose to save settings, the firmware writes these files to the SD card:

- `/sshclient/session.wifi`
- `/sshclient/session.ssh`

Note: the current storage format is plain text. Do not share an SD card that contains real passwords, and do not commit those files to the repository.

## Project Layout

```text
.
├── CardputerZero-SSHclient.ino   # Main firmware source
├── DSC00373.JPG                  # htop demo
├── DSC00374.JPG                  # normal shell demo
├── README.md                     # default English documentation
├── README.zh-CN.md               # Chinese documentation
└── docs/
    ├── UPLOAD_GUIDE.md           # English upload guide
    └── UPLOAD_GUIDE.zh-CN.md     # Chinese upload guide
```

## Current Limitations

- Password authentication only; private key authentication is not implemented.
- No known_hosts fingerprint verification flow yet.
- No interactive retry menu when WiFi connection fails.
- The terminal emulator covers common shell / TUI use cases, but it is not a complete xterm implementation.

## References

- [M5Stack Arduino Board Manager](https://docs.m5stack.com/en/arduino/arduino_board)
- [M5Cardputer Arduino upload guide](https://docs.m5stack.com/en/arduino/m5cardputer/program)
- [M5Cardputer library](https://github.com/m5stack/M5Cardputer)
- [LibSSH-ESP32](https://github.com/ewpa/LibSSH-ESP32)
