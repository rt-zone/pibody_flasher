# Plan: flashing through pogo pins over SWD, without a USB hub

Status: postponed (2026-12-25). Research only, nothing here has been tried on
hardware. The batch in progress is finished through the hub.

## Why SWD

The ESP32-S3 has one USB host port. Without a hub it serves one Pico, and with a
hub about two at a time (8 host channels), whether USB goes through a cable or
through the test points TP2/TP3. A hub chip in the jig (for example CH334F)
would only replace the cables.

SWD needs no hub: one SWCLK shared by all boards and one SWDIO per board. The
ESP sends the same data to all of them, and they erase and write at the same
time. One board alone is not faster than USB; the gain is in the parallel work.

| | Hub, now | SWD, 4 boards | SWD, 7 boards |
|---|---|---|---|
| One load | 2 boards | 15-20 s | 15-20 s |
| Per board, without swapping | about 11 s | 4-5 s | 2-3 s |

The SWD numbers are estimates: erase 7 s (measured over USB, same chip), then
1.4 MB at about 200 KB/s, the speed reported by swd-esp.

## Wiring

Per Pico W:

| Signal | Where |
|---|---|
| SWCLK, GND, SWDIO | three holes in the middle of the board, in this order, SWCLK is the square one; pitch about 2.54 mm (measure it) |
| 5 V | VBUS, pin 40; or 1.8-5.5 V on VSYS, pin 39 |

- 5 V comes from a separate supply. The ESP board cannot give it from its
  battery. All grounds are connected.
- Our boards have pin headers soldered on, so the pogo pins have to reach the
  board between the two rows.
- Free on the ESP header J9: GPIO 1, 3, 12, 13, 14, 16, 17, 43, 44. That is
  SWCLK and up to 7 SWDIO with a spare. GPIO 14, 16 and 17 belong to the SD
  slot, so no card; 43 and 44 are the UART.
- Pin 2 of J9 is the battery, next to 5 V on pin 1.

## How it would work

1. Wake SWD and select core 0 (TARGETSEL 0x01002927) on every SWDIO. Boards that
   do not answer are left out.
2. Load a small program into the Pico's RAM. It erases with 64 KB blocks, takes
   data from a RAM buffer, writes it and computes a checksum.
3. Send the image to all boards at once. Read every board's ACK; one that
   answers WAIT or FAULT breaks the lockstep and is dropped or retried alone.
4. Compare the checksum of each board.
5. Wi-Fi: MicroPython is now checked over USB, which is not there. A second RAM
   program would start the CYW43 chip and leave its MAC address in RAM.

SWD runs up to 24 MHz on the RP2040; expect less over pogo pins.

## Open questions

- Does broadcast writing stay in step over pogo pins, and at what clock?
- Attaching while the board sits in the USB bootloader should work; not
  confirmed by the datasheet.
- Which pogo connectors we have: number of contacts, pitch, travel.

## Order of work

1. One Pico on wires: attach, load a RAM program, flash, checksum.
2. Two boards with a shared SWCLK.
3. Wi-Fi check from RAM.
4. Jig for 4 boards, then 7 if it is worth it.

Needs `arm-none-eabi-gcc` for the RAM programs.

## Sources

- [Pico W datasheet](https://datasheets.raspberrypi.com/picow/pico-w-datasheet.pdf):
  test points, power, SWD holes
- [RP2040 datasheet](https://datasheets.raspberrypi.com/rp2040/rp2040-datasheet.pdf):
  SWD, section 2.3.4
- [huming2207/swd-esp](https://github.com/huming2207/swd-esp): SWD host for
  ESP32-S3, MIT, the best starting point
- [essele/pico_debug](https://github.com/essele/pico_debug): flash routine in the
  target's RAM, MIT

No ready project for flashing several RP2040 in parallel was found.
