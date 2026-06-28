# Build And Upload Guide

[中文文档](./UPLOAD_GUIDE.zh-CN.md)

This guide starts from a fresh clone and ends with the firmware uploaded to an M5Cardputer.

## 1. Prepare Tools

Install Arduino IDE 2.x:

- https://www.arduino.cc/en/software

Prepare the hardware:

- M5Cardputer or M5Cardputer-ADV
- A USB-C cable that supports data transfer
- Optional microSD card

If your computer does not show a serial port after the device is connected, install the USB serial driver recommended by the M5Stack documentation.

## 2. Install The M5Stack Board Package

Open Arduino IDE:

1. Go to `File` -> `Preferences`
2. Add this URL to `Additional boards manager URLs`:

```text
https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json
```

3. Open `Tools` -> `Board` -> `Boards Manager`
4. Search for `M5Stack`
5. Install the M5Stack ESP32 board package

## 3. Install Libraries

Open `Sketch` -> `Include Library` -> `Manage Libraries...`.

Install:

- `M5Cardputer`
- `LibSSH-ESP32`

When Arduino IDE prompts for dependencies while installing `M5Cardputer`, install all of them.

## 4. Clone The Project

```bash
git clone https://github.com/lxzcl/CardputerZero-SSHclient.git
cd CardputerZero-SSHclient
```

If you downloaded a ZIP archive, the extracted folder may have a `-main` suffix. Arduino IDE expects the sketch folder name to match the `.ino` file name. Rename the folder to:

```text
CardputerZero-SSHclient
```

## 5. Open The Sketch

Open this file in Arduino IDE:

```text
CardputerZero-SSHclient.ino
```

Confirm that the sketch name or window title is `CardputerZero-SSHclient`.

## 6. Enter Download Mode

M5Stack's official documentation recommends putting the Cardputer into download mode before uploading:

1. Move the top power switch to `OFF`
2. Hold the `G0` button beside the top switch
3. Connect the USB-C data cable to the computer
4. Release `G0`

After the device enters download mode, select the board and port in Arduino IDE.

## 7. Select Board And Port

Connect the Cardputer to your computer, then configure Arduino IDE:

1. `Tools` -> `Board` -> `M5Stack` -> `M5Cardputer`
2. `Tools` -> `Port` -> select the new serial port
3. `Tools` -> `USB CDC On Boot` -> `Enabled`, if this option exists
4. Keep `Tools` -> `Upload Speed` at the default value; lower it if uploading is unstable

Menu names may vary slightly across M5Stack board package versions. The important parts are selecting `M5Cardputer` as the board and selecting the serial port that belongs to the connected device.

## 8. Compile And Upload

Click `Verify` in Arduino IDE to compile first.

After compilation succeeds, click `Upload` to flash the device.

If upload fails:

- Make sure the USB-C cable supports data transfer
- Reconnect the device and select the port again
- Lower the upload speed
- Close Serial Monitor or any other program using the serial port
- Reinstall or update the M5Stack board package

After upload finishes, move the top switch back to `ON` and restart the device.

## 9. First Run

After boot, the device shows:

```text
SSH Client v5.9
```

If no SD card is present, the firmware enters manual setup mode.

Enter:

1. WiFi SSID
2. WiFi password
3. SSH host address or domain
4. SSH username
5. SSH password

If an SD card is inserted, the firmware asks whether to save WiFi / SSH settings. Saved settings can be loaded on the next boot.

## 10. Remote Host Notes

The remote host must allow SSH password login. On a Linux host, you can usually check SSH service status with:

```bash
sudo systemctl status ssh
```

If the service is not installed or enabled, install OpenSSH Server according to your Linux distribution.

For a better terminal demo, install:

```bash
sudo apt install htop
```

After entering the remote shell, run:

```bash
htop
```

You should see a TUI similar to the demo image on the project front page.

## 11. Security Notes

The current version uses password authentication, and SD card settings are stored as plain text. Recommended precautions:

- Test only on trusted networks
- Do not save production server passwords to the SD card
- Do not upload `/sshclient/session.wifi` or `/sshclient/session.ssh` anywhere public

## References

- M5Stack board package: https://docs.m5stack.com/en/arduino/arduino_board
- M5Cardputer compile and upload: https://docs.m5stack.com/en/arduino/m5cardputer/program
- M5Cardputer library: https://github.com/m5stack/M5Cardputer
- LibSSH-ESP32: https://github.com/ewpa/LibSSH-ESP32
