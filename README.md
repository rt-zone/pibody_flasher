# Stand-alone Pico W flasher

Firmware for the Waveshare ESP32-S3-Touch-LCD-1.46. Plug blank Pico W boards
into a powered USB hub; each one is flashed, booted and checked without a PC.

## Hardware

    charger / power bank -> hub PD input
    hub USB-C plug       -> ESP32-S3 USB-C
    hub USB-A ports      -> up to 4 Pico W

The ESP board cannot supply 5 V from its battery: its USB-C is an input only, so
the hub needs its own power for the Picos. With a USB-C hub, switch the ESP on
from its battery first and connect the hub second; powered up by the hub, the
ESP may get power but no data.

Pico cables must carry data; many micro-USB cables only charge.

Use a plain hub. The ESP32-S3 has 8 USB channels: a hub takes 2, a board being
flashed 3, a waiting board 1. A 7-port hub is usually two hubs, and a built-in
card reader or Ethernet adapter takes channels too, so fewer Picos fit.

Before blaming the ESP, check the hub on a laptop: some have dead USB-A data
lines but still power the board.

Measured on 2026-12-25 with a 5-port hub (built-in SD reader and PD chip, so
room for 2 Picos): a single board takes 17 s, of which erase 7 s, write 4.8 s,
verify 2.7 s, boot and check 2.5 s. With two boards one erases while the other is
written: about 14 s per board, swapping included. The erase uses 64 KB blocks
through a small stub in the Pico's RAM; the bootrom's own command takes 15 s.

## Use

1. Blank boards enter BOOTSEL by themselves. Others: hold BOOTSEL while plugging in.
2. Boards are written one at a time; another board can erase meanwhile.
3. Green row and the Pico's LED blinking: done, take that board out. Label the
   hub's sockets with the port numbers from the screen. Red row: the reason is shown.

The big number is the count of different boards done. It survives power off; a
board plugged in again shows its old number and is not counted twice.

The menu on the touch screen has:

- statistics: boards done today, seconds per board while working (breaks over a
  minute are left out), errors, and a table of the last 60 working days;
- clearing the count (the statistics stay);
- the date. The board's clock loses it at power off unless a backup battery is
  fitted, so the ESP asks for the day when it starts. Boards done before the
  answer are added to that day.

| Key | Action |
|---|---|
| PWR, short | restart; with a PC connected, enters service mode |
| PWR, 2 s | power off (battery only) |
| BOOT, 7 s | clear the count, same as in the menu |

## What is checked

1. Everything written is read back and compared with the image.
2. The board boots and MicroPython answers over USB.
3. The Wi-Fi chip starts and returns its MAC address.
4. The MicroPython version and the number of files match the image.

The first flash sector is written last, so a board pulled out half-way still
enters BOOTSEL without the button.

## Service mode

Connected to a PC at power-up, the ESP stays a serial console instead of a USB
host ("Режим USB"). Then `idf.py flash` works, and over the serial port:

- `s`: image name, count, date, today's statistics, touch controller state
- `l`: log of the last flashing session
- `tYYYYMMDDhhmmss`: set the clock
- `kXXXYYY`: tap the screen at that point, for tests

## Build

Needs ESP-IDF 5.5.

```bash
pip install littlefs-python
python tools/make_image.py /path/to/firmware-1.1.uf2 --name "PiBody 1.1"
idf.py -p /dev/ttyACM0 flash
```

The UF2 must be a full 2 MB image (firmware and files). To change only the Pico
image, run the last two commands again; the count is kept.
`tools/make_font.py` regenerates `main/font.h`.

## Plans

[Flashing through pogo pins over SWD](docs/swd-pogo.md), several boards at once
and without a hub. Postponed.

## License

MIT, see [LICENSE](LICENSE). Not covered by it:

- `components/esp_lcd_spd2010`: Espressif, Apache-2.0
- `main/font.h`: rendered from DejaVu Sans, under the DejaVu fonts license
- `image/pico_img.bin`: a built firmware; MicroPython and the other components
  in it keep their own licenses
