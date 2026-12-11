# Qashqai OBD Gauge · Bill of Materials (BOM)

> This BOM follows the user's Pinduoduo order screenshots (5 screenshots, ordered 2026-11-30). Prices in RMB, listed as list price / actually paid. Chinese version: [BOM.md](BOM.md).
> This BOM has **no supercapacitor** (removed from this build). The screenshots show 15 items (including 2 × 2.7V10F supercapacitors at ¥1.89, excluded); a 16th item was not in the screenshots and is not listed here.

## Main parts (14 items, per the order screenshots)

| # | Part | Spec / notes | Qty | List price | Paid |
|---|------|-------------|-----|-----------|------|
| 1 | Mini560 DC-DC buck module 5A [5V] | 12V red wire goes through the fuse box first, then to IN+; only connect the board once the output reads 5.0V | 1 | ¥4.15 | ¥3.75 |
| 2 | OBD2 Y-splitter cable, 16-pin (15 cm) | Cut off plug B, keep 4 wires: pin 6 CAN-H green, pin 14 CAN-L blue, pin 16 +12V red, pin 4 GND black | 1 | ¥16.15 | ¥13.7 |
| 3 | SN65HVD230DR CAN transceiver module | Blue breakout board (WeSnow-style). **Remove the yellow jumper cap** on the module (120Ω termination resistor) — the car bus already has termination | 1 | ¥9.6 | ¥8.68 |
| 4 | DS18B20 through-hole temperature sensor (1 order = 2 pcs) | Bare-chip type, connects to expansion port GPIO2, with a 4.7kΩ pull-up. Let the chip stick slightly out of the case, don't bury it inside | 1 order (2 pcs) | ¥2.96 | ¥2.68 |
| 5 | ESP32-S3 dev board, 2.8" TFT, no touch, with speaker (ES3N28P) | ESP32-S3 N16R8, 2.8" ILI9341V IPS display 320×240, ES8311 audio. **Do not buy the ES3C28P by mistake** — check the silkscreen reads ES3N28P on arrival. Speaker 40×30×20 mm comes with the board, with wire and a 2P plug for the JP3 SPEAKER socket | 1 | ¥76 | ¥68.76 |
| 6 | Car waterproof fuse box, small, 18AWG / 0.75 mm² + 2A fuse | **The fuse must be 2A** — verify on arrival | 1 | ¥1.9 | ¥1.72 |
| 7 | ATGM336H GPS + BeiDou dual-mode module + antenna | Module + external IPX ceramic active antenna. **Power must come from the IIC port 3.3V — never the 5V pin** on the serial socket; the GPS is a 3.3V part | 1 | ¥19 | ¥17.19 |
| 8 | 1/4W 4.7K metal-film resistor, 1% (10 pcs) | Across the DS18B20 DQ pin and 3.3V | 10 pcs | ¥1.47 | ¥1.34 |
| 9 | Ultra-thin terminal wire MX 51146, 1.25 mm, 4P with wire, 15 cm (5 pcs) | One each for serial / IIC / expansion. All board sockets are MX1.25 — **do not buy GH1.25** | 5 pcs | ¥3.65 | ¥3.31 |
| 10 | 12 mm self-resetting metal button switch, 3–6V, no light | Connects to expansion port IO3, with 2.0 spring-wire, solder-free | 1 | ¥1.5 | ¥1.36 |
| 11 | OBD handmade DIY shell with pins (16) | 16-pin DIY shell with pins (pre-sale item) | 1 | ¥3.5 | ¥3.17 |
| 12 | 1.25 mm male/female mating terminal wire, 4Pin, 15 cm (1 pair) | Male-to-female mating wire | 1 pair | ¥2.54 | ¥2.3 |
| 13 | M5*45 black 304 stainless ultra-thin-head cross flat-head screw + flange nut combo (5 sets) | **Not wing nuts** — flat head + flange nut; verify against the case, not confirmed to fit | 5 sets | ¥5.09 | ¥3.91 |
| 14 | M3*18*7 black thin flat-head screw (100 pcs) | **Head diameter 7 mm, larger than the front-panel Ø6.0 countersink**; verify against the case, not confirmed to fit | 100 pcs | ¥4.99 | ¥3.62 |

**Total: list ¥152.50, paid ¥135.49.**

## Extra (not in the 14 ordered items)

- **3D-printed case**: 5 printed parts (middle frame + front panel + rear cover + base + tilt piece), see `case/` (plus the assembly preview assembled.stl — 6 files total). Black PETG or ASA, 0.2 mm layer height, ≥40% infill, ~¥20–30 printing.
- **Consumables (check at home)**: 3M double-sided tape, hot-melt glue (seal the GPS antenna hole, secure plugs against vibration), heat-shrink tubing.
- **Screw fitment (to be verified, not confirmed)**: M3 head Ø7 mm vs front-panel Ø6.0 countersink; M5 is flat-head + flange nut, not a wing nut. Check against [`docs/外壳设计.md`](docs/外壳设计.md) (Chinese) before assembling.

## Power (as built, no capacitor)

- OBD pin 16 +12V → fuse box (2A) → Mini560 IN+; Mini560 OUT+ 5V → the 5V wire of the board's serial-socket 4P plug. One plug carries GPS signal TX/RX plus power 5V/GND; no soldering on the board.
- **This build has no supercapacitor**: power cuts out immediately when car power is removed — there is no power-fail ride-through. A voltage dip while cranking may reboot the board (by design, and considered normal here).
- GPS power comes from the IIC port 3.3V (shared with the CAN module and DS18B20), never 5V.

## Pre-power checks (check before powering on)

1. Board silkscreen reads ES3N28P;
2. Fuse is 2A;
3. GPS antenna is the external wired type.

Also: never power on before the red wire has passed through the fuse; measure the Mini560 output with a multimeter and confirm ~5.0V before plugging in the board; before flashing firmware over USB, unplug the 4P power plug or cut car power, so the two power sources don't fight.

## Wiring (looking at the OBD socket, pin 1 top-left, wide side of the trapezoid up)

Pin 4 ground (black), pin 6 CAN-H (green), pin 14 CAN-L (blue), pin 16 +12V (red). If unsure, measure with a multimeter: pin 16 to pin 4 should read ~12V. Wiring diagrams: [`docs/接线图.md`](docs/接线图.md) (Chinese), [`docs/接线图_EN.md`](docs/接线图_EN.md) (English).
