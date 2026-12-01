# Wiring

| Part | Connection |
|---|---|
| Raspberry Pi Zero 2 W (or Pi 4) | — |
| NW Digital Radio DV3000 (ASSY1101, AMBE-3000R) | First 26 header pins: serial `/dev/ttyAMA0` (GPIO 14/15), reset on GPIO 4. Unchanged from rpi-Digital-TRX |
| Nextion NX3224T028_011 touch screen | 5 V, GND, and a serial port of its own (below) |
| USB headset | Speaker and microphone; its call button toggles PTT |
| PTT button *(optional)* | GPIO 23 (pin 16) to GND |

## The touch screen's serial port

The display has four pins, labelled on its board: **+5V**, **TX**, **RX** and **GND**. The
supplied cable's colours vary, so go by the labels. Its serial lines are 3.3 V logic (and
5 V tolerant), so they connect straight to the Pi or a 3.3 V adapter. Always cross them over:

```
  display TX  ──►  RX of the port
  display RX  ◄──  TX of the port
  display GND ───  GND
  display +5V ───  5 V (Pi pin 2 or 4; the display draws about 90 mA, more at full brightness)
```

The DV3000 uses the Pi's main serial port, and the Zero 2 W has only one serial port on its
header. **Don't connect the display to pins 8 and 10 as well:** the radio never looks for it
there, and its TX would fight the DV3000's on the Pi's RX pin. So on the **Zero 2 W** the
display needs a port of its own. Use one of these:

### A. The software serial port on GPIO 5 and 6 (no extra parts)

The image includes a driver (`kernel/soft_uart`) that makes two ordinary GPIO pins into a
serial port, `/dev/ttySOFT0`. It times the bits in software, so it runs at **9600 baud**: the
main screen takes about 3 s to draw in full, and opening the list or the menu takes about a
second. A USB adapter or SC16IS752 (B, C) is quicker, if you get one later.

| Pi | Display |
|---|---|
| pin 29 (GPIO 5, TX) | RX |
| pin 31 (GPIO 6, RX) | TX |
| pin 2 or 4 (5 V) | +5V |
| pin 6, 9, 14, 20, 25, 30, 34 or 39 (GND) | GND |

Pins 29 and 31 are clear of the DV3000, which covers pins 1 to 26. Nothing needs configuring:
the driver is loaded at boot, and the radio finds the display on it.

**TX and RX cross over:** the Pi's pin 29 goes to the display's **RX**, and pin 31 to its
**TX**. With them the wrong way round, nothing is damaged, but the display shows its old
project and never answers. Swap the two wires.

- **Flashing `dtrx.tft` over this port** takes about **7 minutes** at 9600 baud, with the display
  showing its own progress bar (see `nextion/README.md`). It's a good way to flash a display
  that won't take the update from its own microSD slot.
- **If the display doesn't answer** (it still shows its old project), its old TFT may have set
  it to a baud rate above 19200, which this port can't reach. Flash `dtrx.tft` through the
  display's microSD slot once: it starts the display at 9600 baud at every power-on.
- `--soft-baud 19200` (in `/etc/init.d/S90dtrx`) doubles the speed, but bits are more often
  garbled when the Pi is busy. `cat /sys/module/soft_uart/parameters/rx_framing_errors` counts
  the characters dropped; at 9600 it stays at or near 0.

How the driver keeps time (`kernel/soft_uart/soft_uart.c`):

- **Sending:** a kernel thread on the last CPU busy-waits for each bit edge and sets the pin at
  its exact time. It holds interrupts off only for the last 25 µs before each edge (module
  parameter `tx_guard_ns`). An interrupt that comes earlier runs before the edge rather than
  across it, so the edge isn't late.
- **Receiving:** an interrupt on every edge of the RX pin. The GPIO interrupt can land on any CPU,
  and the kernel won't let it be moved. So the sender must never hold interrupts off for a
  whole character (`tx_irqs_off=1` does that, for testing only). If it does, the display's
  replies are garbled whenever it answers while the Pi is still sending, and the radio never
  finds it.
- A bit can still be lost now and then when the Pi is busy. The radio redraws one part of the
  screen every second, so a mis-drawn button is put right within half a minute.

### B. A USB serial adapter

A CP2102, CH340 or FTDI adapter, plus a small USB hub, because the Zero 2 W's single USB port
already has the headset. Use the inner micro-USB socket marked **USB**, not PWR IN, through an
OTG adapter or a hub with a micro-USB plug.

| Adapter | Display |
|---|---|
| RXD | TX |
| TXD | RX |
| GND | GND |
| 5V *(or the Pi's pin 2)* | +5V |

If the adapter has a 3.3 V / 5 V jumper, either setting works. The port appears as
`/dev/ttyUSB0` (`/dev/ttyACM0` for some adapters). Nothing needs configuring.

### C. An SC16IS752 I2C UART module (no hub)

This adds two serial ports on the Pi's I2C bus. The image already loads it
(`dtoverlay=sc16is752-i2c,int_pin=24,addr=0x48,xtal=14745600` in `config.txt` on the boot
partition). Channel A appears as `/dev/ttySC0`.

| Module | Pi | Display |
|---|---|---|
| VCC | pin 1 (3.3 V) | |
| GND | pin 6 | GND |
| SDA | pin 3 (GPIO 2) | |
| SCL | pin 5 (GPIO 3) | |
| IRQ | pin 18 (GPIO 24) | |
| TXA | | RX |
| RXA | | TX |

- **Address:** `i2cdetect -y 1` over SSH should show **48**. If it shows another address
  (0x48–0x57, set by the module's A0/A1 jumpers), change `addr=` in `config.txt` to match.
- **Crystal:** most modules have 14.7456 MHz. If yours differs, set `xtal=` to its frequency in Hz,
  or the baud rate is wrong and the display never answers.
- If you power the module from 5 V instead, check that its I2C pull-ups don't then pull SDA/SCL
  to 5 V, which would damage the Pi.

### Raspberry Pi 4

The Pi 4 has spare UARTs, so no adapter is needed. The image enables **UART5**, with TX on
GPIO 12 (pin 32) to the display's RX, and RX on GPIO 13 (pin 33) from the display's TX.
A USB adapter works too.

## Getting at the pins

The DV3000 covers the first 26 header pins. Pins 1–6 (power and I2C), 16 (PTT) and 18
(SC16IS752 IRQ) are among them. Use a 40-pin "1 to 2" GPIO splitter, with the DV3000 on one side
and the wires on the other, or an extra-tall stacking header under the DV3000. Pins 27–40 (the
Pi 4's UART5) are clear of the DV3000 either way.

Don't use GPIO 4 (pin 7: DV3000 reset), GPIO 14/15 (pins 8/10: its serial port) or GPIO 17
(pin 11: the DV3000 holds it low). GPIO 5 and 6 (pins 29 and 31) are the software serial
port's, and GPIO 23 (pin 16) the PTT button's.

## Finding the display

The radio looks for the display by itself, on `/dev/ttySC0`, `/dev/ttyUSB*`, `/dev/ttyACM*`,
`/dev/ttyAMA*` and last `/dev/ttySOFT0`, but never on the DV3000's `/dev/ttyAMA0`. It tries
every baud rate (up to 19200 on `/dev/ttySOFT0`). If the
display is unplugged or restarts, the radio notices within a few seconds and draws the screen
again when it comes back. `events.log` records which port it found (`Touch screen
NX3224T028_011R on /dev/ttyUSB0`). To name the port yourself, edit
`/etc/init.d/S90dtrx` and change `--nextion auto` to, say, `--nextion /dev/ttySC0`.

## Testing

`dtrx-log.txt` on the SD card's boot partition is a copy of the radio's start-up log, made
90 s after it starts. Read it on a PC. It lists the serial ports found and where the display
was found, or why not. On the software serial port it also has a **display probe**, made
before the radio starts. The probe sends `connect` at 9600, 19200, 4800 and 2400 baud:

```
display probe on /dev/ttySOFT0; pins:  gpio-517 (GPIO5 |soft-uart TX ) out hi ; gpio-518 (GPIO6 |soft-uart RX ) in hi IRQ ;
  9600 baud: 69 bytes back, 390 RX edges, framing errors 0
   c   o   m   o   k       1   ,   2   1   5   1   2   -   0   , ...
```

| Probe says | Meaning |
|---|---|
| `comok ...` at 9600 | Wiring and display are fine |
| 0 RX edges at every speed | Nothing reaches pin 31: TX/RX swapped, a loose wire, or the display unpowered |
| Edges but no `comok` | The display is at another baud rate (see above), or the bits are garbled |
| RX pin `in lo` | The display's TX isn't connected, or the display is off |

The radio's own `No touch screen found (...)` message in `events.log` includes the bytes it
got back, if any.

The log also has the Wi-Fi state: the address, packets sent and received, a ping to the
router, `iw` link statistics and the networks in range.

Over SSH (`ssh root@dtrx`, or the Pi's address; it needs your key in `authorized_keys` on the
boot partition), with the radio stopped (`/etc/init.d/S90dtrx stop`):

1. `ls /dev/ttyUSB* /dev/ttySC* /dev/ttySOFT*` shows the port.
2. `digital-transceiver --display-message "Hello" "from the Pi"` draws two lines on the display.
   This needs the TFT with its fonts (see `nextion/README.md`).
3. `gpiomon -B pull-up gpiochip0 23` prints an event when the PTT button is pressed (optional).

Then `/etc/init.d/S90dtrx start`.

### The touch screen

If the screen draws but touches do nothing, or hit the wrong thing, turn on the touch log.
Add `export DTRX_TOUCH_LOG=1` after `export HOME=/root` in `/etc/init.d/S90dtrx`, then
restart the radio. Each touch goes to `/var/log/dtrx.log`, with the display's raw bytes, the
position, and the button it hit:

```
touch frame 67 00 b3 00 60 01
touch down x=179 y=96 page=0 act=2 targets=12 ...
```

- **x changes but y is always 0** (or the other way round): one axis of the display's touch
  panel is faulty. Recalibrating can't fix it. Send `touch_j` with the radio stopped:
  `stty -F /dev/ttySOFT0 9600 raw -echo; printf '\377\377\377touch_j\377\377\377' > /dev/ttySOFT0`.
  On a faulty panel the calibration never finishes. Replace the display, then flash `dtrx.tft`
  to the new one.
- **Both change but touches land in the wrong place:** recalibrate with `touch_j` (above), or
  keep a finger on the screen while powering it on.

### The AMBE board

If `events.log` says `the AMBE chip did not answer on /dev/ttyAMA0; using software vocoders`,
check that the DV3000 is pressed fully onto the header, then power the Pi off and on.
`cat /proc/tty/driver/ttyAMA` shows the bytes sent and received on its port. `rx:0` means
nothing has come back from the board.
