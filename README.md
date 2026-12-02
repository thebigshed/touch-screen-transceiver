# Touch Screen Transceiver

A stand-alone digital voice network radio on a **Raspberry Pi Zero 2 W**, run from a
**Nextion NX3224T028** 2.8" touch screen. It listens and transmits on DMR, D-Star, YSF, P25,
NXDN and M17, and receives DAPNET pages, over Wi-Fi. The **DV3000 AMBE-3000** board encodes and
decodes AMBE in hardware, and a **USB headset** does the audio.

It combines two earlier projects into one that builds on its own:

- **rpi-Digital-TRX** provides the radio, the AMBE board driver, the networks, the audio and the
  Buildroot SD card image. Its 20×4 LCD, GPIO buttons, rotary encoders and LEDs are gone.
- **Touch_Screen** provides how the Nextion is driven: the Pi draws the screen with serial
  commands and reads raw touches, and the TFT uploader is now built into the radio app. The
  desktop designer tool isn't needed and isn't included. The display only needs a TFT holding
  three fonts (`nextion/README.md`).

<p align="center"><img src="docs/photos/radio.jpg" alt="The radio's Nextion touch screen, listening on D-Star" width="600"></p>

*The radio running on the NX3224T028, listening to a D-Star reflector (the caller's callsign is
blurred). It was taken on an earlier build, which showed the TX mode (here DSTR) with an
orange fill. The current build marks it with an amber outline instead, as in the screenshots
below.*

| Main screen | Destination list | Menu |
|---|---|---|
| ![Main screen](docs/screenshots/main.png) | ![Destination list](docs/screenshots/list.png) | ![Menu](docs/screenshots/menu.png) |
| The modes (fill: listening; amber outline: TX mode), where PTT goes, the call on air, volume and PTT | Pick a reflector or talkgroup for the TX mode; `*` marks the one in use | Brightness, dimming, station details and shut down |

*The screen as the app draws it on the 320×240 display, shown at double size. It was rendered
by an emulator with sample settings and no network (hence the DMR warning in the status bar).
On the main screen DMR is listening, YSF is the TX mode and listening, DSTR, P25 and M17 are
off, and NXDN isn't set up.*

## Using the screen

```
+-------------------------------------------+
| IP address / problem      12:41 |  MENU   |
+------+------+------+------+------+--------+
| DMR  | DSTR | YSF  | P25  | NXDN |  M17   |   mode buttons
+------+------+------+------+------+--------+
| DSTR | REF001 C                      |  v |   TX destination: tap to pick
+-------------------------------------------+
| M6ABC                            DSTR     |   the call on air
| Name                             0:07     |   (or the last one heard)
| >CQCQCQ                                   |
+-------+-------+-------+-------------------+
|   -   |  80%  |   +   |       PTT         |   volume, mute, PTT
+-------+-------+-------+-------------------+
```

**Mode buttons.** Tap one to listen to that mode or stop listening (RX on/off). Hold one for
under a second to make it the TX mode; that also turns its RX on, because the radio only
transmits on a mode it is listening to.

The fill shows listening, the outline shows the TX mode, and the text is always white (dim on
a disabled mode), so it reads on every fill.

| Button | Meaning |
|---|---|
| Grey, dim text | **Disabled**: the mode isn't connected (`network.modes` in `settings.json`) |
| Grey, white text | **Off**: connected, but not listening (RX off) |
| Green | **Listening** (RX on) |
| Bright blue | **Active**: a call is being heard in this mode right now |
| Amber outline | The **current TX mode** (where PTT goes); the fill still shows whether it's listening |
| Red | **Transmitting** |

A bright green bar along the bottom of a button means it's listening. So a green button with an
amber outline is the TX mode and is being listened to, and a grey one with an amber outline is
the TX mode with listening switched off (PTT is then grey too: see below).

**Destination (the dropdown).** The row under the modes shows the TX mode and where PTT goes:
the reflector, the talkgroup, or for DMR the talkgroup or private call. It turns amber when not
linked. Tap it to open the list:

- **< >** at the top change the TX mode, and the list follows.
- Tap a row to link to it. For DMR, tap a row to transmit to that talkgroup. The current one is
  marked `*` in amber.
- The right-hand column scrolls: ▲ and ▼ move a page and repeat while held. Tap the bar between
  them to jump, which is handy for D-Star's thousands of reflectors.
- For D-Star and M17, **Mod < >** at the bottom changes the module letter (e.g. REF001 C → E for
  the echo test). For YSF, P25 and NXDN, **Unlink** drops the link. **Close** goes back.
- The DMR list is `transmit.dmrTalkgroups` in `settings.json` (`"<id> <name>"`); the Parrot
  (`testCall.dmrEchoId`) is called privately.

**Volume and PTT.** **−** and **+** step the volume by 5% and repeat while held. Tap the level to
mute; it turns amber and shows MUTE. **PTT** is hold to talk. With `transmit.latch: true` in
`settings.json`, tap it once to start and again to stop. PTT is grey until the station settings
are filled in, and while the TX mode's RX is off: you can only transmit on a channel you are
monitoring. This applies to every PTT: the screen, the headset and GPIO 23 all get *Cannot
transmit: D-Star RX is off*. Turning a mode's RX off while transmitting on it stops the
transmission. The headset's call button toggles PTT, and a button on GPIO 23 (optional) works
as hold to talk. Transmissions stop after `transmit.timeoutSec` (180 s).

**Menu.** Brightness, how soon the screen dims (30 s, 1 min, 5 min or never), the callsign, IP
address and vocoder, and **Shut down**. Shutting down asks you to confirm, unlinks from the
networks and powers the Pi off. Unplug it when the screen says **Safe to unplug**.

**Other behaviour.**
- The status bar shows the IP address, or a problem in amber: a failed login, *Pi-Star online*,
  no network, or a new DAPNET page. A page also shows in the call panel for 15 s, and any touch
  clears it.
- The screen dims when idle. A call or a touch brightens it, and the first touch on a dimmed
  screen only wakes it, so it can't key PTT by accident.

## Hardware

See [docs/wiring.md](docs/wiring.md). In short:

| Part | Connection |
|---|---|
| Raspberry Pi Zero 2 W (WH, or solder a header on) | — |
| DV3000 (ASSY1101, AMBE-3000R) | First 26 header pins, `/dev/ttyAMA0` at 230400 baud, reset on GPIO 4 |
| Nextion NX3224T028_011 | 5 V and GND from the Pi. Serial on **GPIO 5/6 (pins 29/31)**, a software serial port at 9600 baud with no extra parts, or for full speed **a USB serial adapter** (with a small USB hub) **or an SC16IS752 I2C UART module**. On a Pi 4, UART5 on pins 32/33. Never pins 8/10, the DV3000's |
| USB headset | USB (through the hub, if the display uses a USB adapter) |
| PTT button (optional) | GPIO 23 (pin 16) to GND |

| Mode | Codec | Where it runs |
|---|---|---|
| DMR, NXDN, YSF DN | AMBE+2 | AMBE board |
| D-Star | AMBE | AMBE board |
| P25, YSF VW | IMBE | Software (OP25 / mbelib) |
| M17 | Codec2 | Software |

## The display's TFT

Make `nextion/dtrx.tft` once, in the Nextion Editor (a blank page and three fonts, about five
minutes), and copy it to the SD card's boot partition. The radio flashes it to the display at
the next boot. Step by step: [nextion/README.md](nextion/README.md).

## Building

| Board | Command | Image |
|---|---|---|
| Raspberry Pi Zero 2 W | `./build.sh` | `output-zero2w/images/sdcard.img` |
| Raspberry Pi 4 | `BOARD=rpi4 ./build.sh` | `output/images/sdcard.img` |

The first build fetches Buildroot 2026.02.3 and builds everything, which takes a while. To reuse
the downloads from rpi-Digital-TRX, point `BR2_DL_DIR` at its folder, e.g.
`BR2_DL_DIR=~/Code/Radio/rpi-Digital-TRX/buildroot/dl ./build.sh`. After changing the app,
`./build.sh digital-transceiver-rebuild all` rebuilds only that. After removing packages from a
fragment, run `./build.sh clean all`.

The image is a minimal Buildroot system with no desktop: Qt 6 Core and Network, PulseAudio
(system mode), wpa_supplicant, chrony, Dropbear SSH, i2c-tools and libgpiod tools.

### Trying the app on a PC

```sh
cmake -S app -B app/build && cmake --build app/build -j
app/build/digital-transceiver --nextion /dev/ttyUSB0
```

This needs Qt 6 (Core, Network) and, for M17 audio, Codec2. With the display on a USB serial
adapter, it runs the same screen as on the Pi. It uses the PC's settings in
`~/.config/digital-transceiver/digital-transceiver/`, so it logs in to the networks with them.
Don't run it while the radio, the desktop app or a Pi-Star is online with the same IDs.

## Setting up the SD card

1. Write the image to the card, e.g.
   `sudo dd if=output-zero2w/images/sdcard.img of=/dev/sdX bs=4M conv=fsync`. Write to the whole
   card (`/dev/sdX`), not a partition.
2. On the card's boot partition (FAT), add:

   | File | What it's for |
   |---|---|
   | `wpa_supplicant.conf` | Your Wi-Fi network (2.4 GHz). Copy `boot-examples/wpa_supplicant.conf` and fill it in |
   | `settings.json` | Your Digital Transceiver settings: callsign, DMR ID, hotspot ID, BrandMeister password, modes. Copy the desktop app's `~/.config/digital-transceiver/digital-transceiver/settings.json` |
   | `dtrx.tft` | The display's TFT (`nextion/`), flashed once and then renamed `dtrx.tft.applied` |
   | `authorized_keys` | Optional: SSH public keys, for `ssh root@dtrx` |
   | `network.txt` | Optional: a fixed address, used only if the router gives none (`address=192.168.1.50/24`, `gateway=192.168.1.1`, `dns=8.8.8.8`, one per line) |

   `settings.json` is copied in at the first boot and then renamed `settings.json.applied`, so
   changes made on the radio are kept. The Pi also saves its SSH host key here, as
   `dropbear_ed25519_host_key`, at the first boot. Leave it there: it keeps the key the same
   when the system is rewritten, so SSH doesn't warn that the host has changed.

   To update an existing card without losing these, write only the system partition:
   `sudo dd if=output-zero2w/images/rootfs.ext2 of=/dev/sdX2 bs=4M conv=fsync`. The radio's
   own settings live on that partition, so first put the current ones back on the boot
   partition as `settings.json` (copy them off over SSH, or from the old partition).
3. Plug in the headset (and the hub and serial adapter, if used), and boot.

Give the radio its own DMR hotspot ID (your DMR ID plus two digits, e.g. `…03`), and don't run
it at the same time as the desktop app or a Pi-Star with the same settings: they would log in
with the same IDs. Only transmit if you hold an amateur radio licence. Test with the parrots, not
busy talkgroups.

Wi-Fi: the Zero 2 W's Wi-Fi chip, with this build's wpa_supplicant 2.11, joins the network
but then passes no traffic unless its own handshake offload is turned off. The image does this
(`/etc/modprobe.d/brcmfmac.conf`: `options brcmfmac feature_disable=0x82000`). If Wi-Fi joins
but gets no address, `dtrx-log.txt` shows the packet counts and link statistics.

Logs: `/var/log/dtrx.log` (the app, and TFT flashing; lost at power-off, but copied to the boot
partition as `dtrx-log.txt` 90 s after the radio starts), and
`/root/.local/share/digital-transceiver/digital-transceiver/events.log` (links, the display,
PTT).

## Layout

```
build.sh            Configure and build the SD card image (BOARD=zero2w by default, or rpi4)
app/                The radio app (CMake, Qt 6 Core and Network)
  src/              Radio (networks, decoding, calls, transmit), AmbeChip (DV3000),
                    TouchPanel (the screen and touches), Nextion (the display's serial
                    protocol and TFT upload), HeadsetButtons, Gpio (PTT button)
  third_party/      mbelib (AMBE / IMBE decoding) and the OP25 vocoder (encoding)
kernel/soft_uart/   The software serial port on GPIO 5/6 (/dev/ttySOFT0), a kernel module;
                    test/ checks its receiver against simulated interrupt delays
nextion/            The display's TFT (dtrx.tft) and how to make it
docs/               Wiring, screenshots, a photo of the radio
external/           Buildroot external tree: configs, packages (codec2, the app, soft-uart), board files,
                    init scripts (boot-partition config, Wi-Fi, TFT flashing, the app)
boot-examples/      Example files for the boot partition
buildroot/, output*/  Fetched and built by build.sh (not part of the source)
```

## Licence

GPL-3.0-or-later (see `LICENSE`), the same as Digital Transceiver and rpi-Digital-TRX, whose code
it reuses. mbelib (`app/third_party/mbelib`, ISC) and OP25 (`app/third_party/op25_vocoder`, GPLv3)
keep their own licences. AMBE and IMBE are covered by patents in some countries; check where you
stand before using the software vocoders.
