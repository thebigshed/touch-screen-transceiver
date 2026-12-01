# The touch screen's TFT (`dtrx.tft`)

The display is a Nextion **NX3224T028_011** (2.8", 320×240, resistive touch, Basic series).

The radio draws the whole screen itself over the serial port, using `cls`, `fill`, `draw` and
`xstr`, and it reads touches as raw coordinates (`sendxy=1`). So the display's TFT doesn't need
any buttons, pages or code. It only needs **three fonts**, because Basic-series panels can't
receive fonts over serial. Once a TFT with these fonts is flashed, every change to the screen
layout is made in the app (`app/src/TouchPanel.cpp`), and the display never needs flashing again.

Put the finished file here as **`nextion/dtrx.tft`**, so it stays with the project.

## Making `dtrx.tft` in the Nextion Editor (about 5 minutes)

The Nextion Editor is free from nextion.tech. It runs on Windows, or on Linux under Wine. A TFT
can only be compiled by the Editor; nothing else can make one.

1. **File > New**, and save the project as `dtrx.HMI`.
2. **Device**: *Basic* series, **NX3224T028_011**. **Display**: choose the horizontal direction
   that gives **320 × 240** (90° on most Editor versions). The direction is built into the TFT,
   so the app assumes landscape. Keep the character encoding at **iso-8859-1**.
3. **Tools > Font Generator**: make three fonts. Use a **monospaced** typeface, for example
   Consolas, Courier New or DejaVu Sans Mono, because the layout assumes every character is half as
   wide as the font is high. Include the ASCII characters (that's all the app sends). Generate
   them **in this order**, and say *Yes* to adding each one to the project:

   | Font ID | Height | Used for |
   |---|---|---|
   | 0 | **16** | status bar, mode buttons, names, small text |
   | 1 | **24** | destination, list rows, messages, button labels |
   | 2 | **32** | callsign on air, PTT, volume − / + |

   The **Fonts** panel (bottom left) must then list them as 0, 1 and 2, with heights 16, 24 and
   32.
4. Leave **page0** empty. Optionally set its background to black (`sta` = solid colour,
   `bco` = 0). Add no components and no code.
5. **File > TFT file output** (or **Compile** and then **Output**), and save it as
   **`dtrx.tft`**.

Keep `dtrx.HMI` here too if you like, so the fonts can be regenerated later.

> If a font is missing, the screen stays black where the text should be, and the radio's event
> log (`events.log`) says `display: invalid font: the display's TFT doesn't have fonts 0, 1 and 2`.

## Flashing it

Use any one of these:

- **From the SD card (easiest):** copy `dtrx.tft` onto the SD card's boot partition, next to
  `settings.json`. At the next boot the radio flashes it to the display over its serial port
  (about 30–60 s, or about 7 minutes on the software serial port on GPIO 5/6, with the
  display showing its own progress bar), then renames it
  `dtrx.tft.applied`. If flashing fails, the file stays there and is tried again at the next
  boot; `dtrx-log.txt` on the boot partition says why.
- **Over SSH**, with the radio stopped:
  ```
  /etc/init.d/S90dtrx stop
  digital-transceiver --ambe /dev/ttyAMA0 --nextion-upload /boot/dtrx.tft
  /etc/init.d/S90dtrx start
  ```
  Add `--nextion /dev/ttyUSB0` (or `/dev/ttySC0`) to name the port, and `--upload-baud 921600`
  for a faster upload if your adapter manages it. The default is 115200, or 9600 on
  `/dev/ttySOFT0`.
- **From a PC** with a USB serial adapter wired to the display: build the app (see the main
  README) and run `app/build/digital-transceiver --nextion /dev/ttyUSB0 --nextion-upload nextion/dtrx.tft`.
- **From the display's own microSD slot:** put `dtrx.tft` alone in the root of a FAT32 card
  (32 GB or smaller), insert it with the display off, and power on. When it says *Update
  successed!*, power off and **remove the card**, otherwise it flashes again at every power-up.

If the microSD update sits at *SD Card Update...* with no progress bar, the display isn't
reading the card. Some displays are fussy about cards, or are short of power while the Pi
boots. Flash it over its serial port instead (the first two ways above). That works on the
software serial port too: it takes about 7 minutes.

The uploader tries Nextion's fast v1.2 protocol (`whmi-wris`), which skips data the display
already holds, and falls back to v1.1 (`whmi-wri`) for older firmware. If an upload stops part
way, the display stays in upload mode: power-cycle it and flash again.

## What the app sets up at run time

The app finds the display on its own, at any baud rate, and moves it to 115200 baud. It also
saves that rate in the display (`bauds=115200`), so later starts are quick. On the software
serial port (`/dev/ttySOFT0`) it stays at 9600 baud, the rate `dtrx.tft` starts at. It then sets
`bkcmd=2` (report errors), `sendxy=1` (touch coordinates), `thsp=0`, `ussp=0` (never sleep: the
app dims the backlight itself) and `thup=1`. Brightness is set with `dim`. The level you choose
in the menu is kept by the app (in `~/.config/digital-transceiver/touch-screen.conf`), not in
the display.

The app draws only what has changed. It also redraws one part of the screen every second, so
anything mis-drawn (a command garbled on the way) is put right within about half a minute.
