# Qashqai OBD Gauge — Wiring Diagrams (final, updated 2026-12-10, v11 no-capacitor)

Car: 2017 Nissan Qashqai 2.0L (J11). Main board: LCDWiki ES3N28P.
Ground rule: never cut the car's wires — only modify the Y-splitter cable. Full list with prices: [BOM_EN.md](../BOM_EN.md) (14 items, ¥135.49 paid, no supercapacitor).

> Note: design-process images under `mockup/` (e.g. the void solder-point diagram) are not shipped with this repo; wire per this document and the two PNG diagrams.

![Figure 1: Power + CAN](接线图-图一-供电CAN.png)

![Figure 2: Peripherals](接线图-图二-外设.png)

**Connector type (verified 2026-11-25 against the official product page and the official back-side photo):** all sockets on the board are **1.25 mm pitch, MX1.25 type** (marked MX on the socket; not compatible with GH1.25 — do not buy GH). Connectors with wire to buy: **MX1.25 4P with wire ×3** (one each for serial / IIC / expansion; the serial one carries power — use 26AWG or thicker wire, 20 cm long); no need to buy the speaker 2P (the speaker comes with its own wire and plug). Pin order (back-side silkscreen, top to bottom): serial = RXD/TXD/GND/5V; expansion = IO2/IO3/IO14/IO21; IIC = 3.3V/GND/IO15(SCL)/IO16(SDA) — exactly matching the wiring below.

## 1. Signal tap: modify the Y-splitter cable

- Y-splitter male plug → car OBD port
- Female socket A → plug back whatever device was there before (use as normal)
- Female socket B → **cut off the plug**, keep only 4 wires; cut the other 12 short and tape each one off separately with electrical tape

The 4 wires to keep from socket B (label them by pin before cutting, then verify continuity against the male plug with a multimeter after cutting):

| OBD pin | Signal | 4-core wire color |
|---|---|---|
| 6 | CAN-H | Green |
| 14 | CAN-L | Blue |
| 16 | +12V constant | Red |
| 4 | Ground GND | Black |

## 2. The other end of the 4-core wire splits two ways

**Signal path (to the CAN module)**
- Green (CAN-H) → SN65HVD230 module CANH terminal
- Blue (CAN-L) → SN65HVD230 module CANL terminal
- Black (ground) → CAN module GND (shares the same black wire with the power ground below; they join at the buck module)

**Power path (to the buck module)**
- Red (pin 16, 12V) → **fuse box (2A)** → Mini560 input IN+ (keep the fuse box outside the case, next to the OBD port where it's easy to reach)
- Black (ground) → Mini560 input IN−
- Mini560 output OUT+ 5V (red wire) → **the 5V wire of the board's serial-socket (UART) 4P plug** (solder-free version since 2026-11-25: serial socket silkscreen RXD/TXD/GND/5V; one 4P plug carries GPS signal TX/RX plus power 5V/GND, no soldering anywhere on the board; the earlier 16:16 soldering plan is void, as is the mockup/solder-points.png solder-point diagram)
- ⚠️ Before powering the board from the serial socket 5V pin for the first time, check continuity with a multimeter: the serial socket 5V pin and the USB-C port 5V should be connected (same 5V rail). If not, do not wire it this way — report back first.
- Mini560 output OUT− (black wire) → the plug's GND wire (power ground; GPS ground moved to the IIC port, 2026-11-29)
- Verify at home first after wiring: power on, measure the output = 5.0V before plugging in the board; first power the board with 5V to check the screen lights up, then install in the car; put a dab of hot-melt glue on the plug to stop it shaking loose
- ⚠️ Before plugging in USB to flash firmware, unplug this 4P plug or cut car power (unplug the Y-splitter male plug) so the two power sources don't fight

## 3. CAN module ↔ ES3N28P board

| CAN module | ES3N28P board |
|---|---|
| TX | Expansion port IO14 (board transmits to the car) |
| RX | Expansion port IO21 (board receives car data) |
| 3.3V | IIC port 3.3V |
| GND | IIC port GND |

- Expansion port = the board's 1.25 mm 4P socket (IO2/3/14/21); CAN uses only IO14/IO21. IO2 is for the temperature sensor (section 4), IO3 for the page button (section 8).
- CAN module 3.3V/ground come from the **IIC port** (the serial socket's single 4P plug is for GPS signal + car 5V power, see sections 2 and 6); verify pin order against the silkscreen on arrival.
- **Yellow jumper cap on the module (120Ω termination resistor): remove it when installing in the car.** The car bus already has termination.
- If the bench test keeps showing NO LINK and the wiring is correct, first try swapping TX/RX — it won't damage anything.

## 4. DS18B20 temperature sensor (cabin temperature)

| DS18B20 pin | Connects to |
|---|---|
| VDD (3.3V) | IIC port 3.3V (shared with the CAN module) |
| GND | IIC port GND |
| DQ (data) | Expansion port IO2 |

- **A 4.7kΩ pull-up resistor must be connected between DQ and 3.3V** (1/4W, 4.7K, 1%) — without it, no reading.
- Route the sensor wire out through the case's bottom wire slot, with the chip sticking slightly out of the case to measure air temperature (inside the case it reads high from board heat).

## 5. Power (as built, no capacitor)

- Mini560 output 5V feeds the board directly, no supercapacitor: power cuts out immediately when car power is removed — there is no power-fail ride-through. A voltage dip while cranking may reboot the board, which is normal for this design.

## 6. GPS module ATGM336H (GPS + BeiDou dual-mode, ¥18 with antenna)

| GPS module | ES3N28P board |
|---|---|
| TX | Serial socket IO44 (RXD0) |
| RX | Serial socket IO43 (TXD0) |

> ⚠️ **2026-12-02 full-review P0-1 correction:** the vendor datasheet says GPIO43=TX0, GPIO44=RX0 (ESP32-S3 defaults U0TXD=43 / U0RXD=44); the LCDWiki web pin table has them backwards (RXD0(IO43)/TXD0(IO44) is a typo). The old wiring (TX→IO43, RX→IO44) and old firmware (RX=43/TX=44) were both reversed, and GPS would not work at all. **The GPS module TX must go to the MCU RX (IO44), and RX to the MCU TX (IO43)**; firmware was updated to `Serial0.begin(9600, SERIAL_8N1, 44, 43)`.

| VCC | **IIC port 3.3V** (shared with CAN module and DS18B20 — 3 devices) |
| GND | **IIC port GND** (shared with CAN, DS18B20, and the button — 4 devices; moved from the serial socket on 2026-11-29) |

- ⚠️ Corrected 2026-11-24: the serial socket power pin is **5V** (official back-side silkscreen RXD/TXD/GND/5V), not 3.3V as first assumed — the GPS is a 3.3V part, so **never connect it to this 5V pin**; the 5V pin is instead used as the car 5V input (solder-free version since 2026-11-25: same 4P plug as the GPS signal, see section 2). GPS signal TX/RX use the serial socket; ground and power both go through the IIC port (changed 2026-11-29: GPS ground moved from the serial socket to the IIC port, together with 3.3V; all grounds on the board are connected, so electrically it's the same).
- Antenna is an external wired ceramic active antenna (about 15.7 long): layout v3 (2026-11-25) puts it on the **outside of the rear cover** (directly below the GPS module, facing back/up), with the IPEX cable through a Ø3.5 hole in the rear cover, sealed with hot-melt glue. The old "stick it inside on a 27×27 pad" plan is void (the 40×35 speaker took that space inside).
- Firmware: 9600 baud / NMEA by default, initialized at 10 Hz; used for real speed/mileage calibration, offline clock, trip logging, and parking position.

## 7. Order of work (hard rules)

1. Cut power before wiring (unplug the Y-splitter male plug first)
2. Do not power on before the red wire has passed through the fuse
3. Before powering on, measure the Mini560 output with a multimeter and confirm ~5.0V before plugging in the board
4. First time in the car: idle bench test only, do not drive with loose wiring

## 8. Page button (12 mm, self-resetting, flat head, no light; added in the 2026-12-02 review)

| Button pin | Connects to |
|---|---|
| One pin | Expansion port IO3 |
| Other pin | IIC port GND (shared with CAN, DS18B20, GPS — 4 devices) |

- Button connects to expansion port IO3 + ground; firmware uses INPUT_PULLUP (pressed = low), with 2.0 spring-wire, solder-free.
- Short press cycles through the pages; long press 1 second is reserved for the phase-2 voice-wake interface; long press 3 seconds branches: clear fault codes when a code is present / toggle recording in listen mode / confirm maintenance when a maintenance banner is showing.
- Cut car power before plugging in USB to flash firmware.

## 9. Speaker (board JP3 SPEAKER socket; added in the 2026-12-02 review)

| Speaker wire | Connects to |
|---|---|
| SP+ | Board JP3 SPEAKER socket SP+ |
| SP− | Board JP3 SPEAKER socket SP− |

- The speaker comes with its own wire and plug; plug it straight into the board JP3 SPEAKER socket (2P), no need to buy a plug. Mount the speaker centered inside the rear cover, sound holes at the bottom.
- Speaker driver (ES8311 I2S: MCLK=IO4, BCLK=IO5, WS=IO7, DOUT=IO8, DIN=IO6, AMP_EN=IO1 active-low) was not implemented in firmware v1.0; warm-up alarms show as a screen banner only for now. Wire it up now and it will sound once the driver is added.

---

## Appendix: alternative board wiring (not purchased — do not wire this way)

- **CYD ESP32-2432S028R Plus**: CAN module TX→IO27, RX→IO35, 3.3V/ground from the expansion port. LCD pins 14/12/13/2/15/21, ST7789 + BGR + no color inversion; IO22 is the on-board RGB LED — do not use it.
- **NiceMCU-S3-2.8IPS**: I2C expansion port brings out 3.3V/IO3/IO2/GND; one 4-wire JST goes straight to the CAN module: IO3→module TX, IO2→module RX. IO3 is a boot strapping pin — if it misbehaves, move TX to IO21.
