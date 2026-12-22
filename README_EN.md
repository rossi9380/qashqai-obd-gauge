# Qashqai OBD Gauge

**Author: by: Douyin search Asai · by：抖音搜索啊赛 · rossi9380** | Gauge-specific work is noncommercial-licensed; commercial use needs permission (see [LICENSE](LICENSE))

**A ¥135 DIY car gauge**: ESP32-S3 + 2.8" color screen. Plug it into the OBD port and get 12 switchable gauge themes, audible alarms, DTC clearing, CAN listening, GPS, and a voice-assistant page. Developed on a real 2017 Nissan Qashqai (J11, 2.0L + CVT). Anything it cannot read shows `--` — never fake data.

> [中文](README.md) · [Manual](MANUAL_EN.md) · [使用手册](MANUAL.md) · [BOM](BOM_EN.md) · [物料清单](BOM.md) · [Wiring](docs/接线图_EN.md)

![King](docs/screenshots/01-king.png)

## Highlights

- **12 themes, one button**: King / Moto / Arc / Arc II / Tach / Health / GPS / GT3 / Retro / Simple / XiaoZhi voice page / Diagnostics. Short-press to switch pages; 6-second self-test sweep on power-on.
- **Real OBD data**: RPM, speed, coolant temp, voltage, load, intake temp, ignition advance, throttle pedal, fuel trims, average consumption, trip distance, and more. Unsupported or disconnected values show `--`.
- **CAN listening (listen-only)**: gear position, doors, turn signals and other broadcast signals OBD cannot read; record and export raw frames to calibrate new signals yourself.
- **Alarms you can hear**: distinct beep patterns + subtitle banners for warm-up, over-rev, and coolant/voltage faults; new DTCs show a banner without beeping.
- **DTC clearing with triple protection**: only at speed 0 with ignition on and engine off; codes are saved to the trip log before clearing and re-read afterwards.
- **Voice assistant page (quiet mode)**: wake word is disabled by default (no false triggers from music); long-press the button for 1 s to talk in the background without leaving the current gauge page, with a top banner showing listening/thinking/not-heard. Automatic events (alarms, engine-off, warm-up) never speak or switch pages on their own — banner/beeps/summary page only. Voice page-switching, data queries, DTC explanations, memos and trip summaries are wired up in code (needs network access to a XiaoZhi server — see Known Issues). To enable a wake word, see Manual 5.2.
- **Weather & clock**: public Open-Meteo API, no key needed; city from GPS fix, with a configurable default city (Beijing) when there is no fix.
- **Details**: auto day/night brightness by GPS time, onboard RGB LED follows RPM, DS18B20 cabin temperature, ignition-off farewell screen with trip summary, birthday greeting (set your own), trip logs in onboard LittleFS.
- **GPS full-info page**: live track with auto aspect-fit scaling, mini compass that rotates with heading, HDOP accuracy, 2D/3D, GPS/BeiDou per-constellation satellite counts, per-satellite signal bars, GPS vs OBD speed comparison, clock-source indicator, and a stored parking position with distance/bearing.
- **Voice polish**: replies are pre-buffered (~0.6 s) to avoid stutter on mobile WiFi; voice page-switches stay on the target page instead of being pulled back; on-screen data (satellites, speed, RPM, load, gear, doors, indicators…) can be queried by voice, with honest "no data" instead of stale values.
- **"Home" card is unconfigured by default**: connects to nothing, ships with no personal accounts or addresses. Hook up your own smart-home service per the manual.

## Theme Gallery (12 pages)

| | | |
|---|---|---|
| ![King](docs/screenshots/01-king.png) | ![Moto](docs/screenshots/02-moto.png) | ![Arc](docs/screenshots/03-arc.png) |
| **0 · King** — big round tach + info column, character reacts to RPM | **1 · Moto** — motorcycle style, RPM arc + history curve | **2 · Arc** — arc RPM band + data tiles |
| ![Arc2](docs/screenshots/04-arc2.png) | ![Tach](docs/screenshots/05-tach.png) | ![Health](docs/screenshots/06-health.png) |
| **3 · Arc II** — thick amber arc, cabin temp, big bottom bar | **4 · Tach** — large avatar, four expressions follow RPM | **5 · Health** — health status cards (fuel slot now shows run time) |
| ![GPS](docs/screenshots/07-gps.png) | ![GT3](docs/screenshots/08-gt3.png) | ![Retro](docs/screenshots/09-retro.png) |
| **6 · GPS** — speed, satellites, fix status | **7 · GT3** — gradient RPM arc + big center speed | **8 · Retro** — retro dial |
| ![Simple](docs/screenshots/10-simple.png) | ![XiaoZhi](docs/screenshots/11-xiaozhi.png) | ![Diag](docs/screenshots/12-diag.png) |
| **9 · Simple** — 2×3 data grid at a glance | **10 · XiaoZhi** — clock, weather, vehicle card (Home card unconfigured) | **11 · Diag** — system status & diagnostics |

Screenshots are 320×240 frames: all but the XiaoZhi page are host-rendered frames of this firmware (sample data; GPS page shown without a fix, coordinates not published); the XiaoZhi page is an on-screen frame from the previous version (city name covered, home card unconfigured by default). All 12 pages are shown; the old Circular and Radar pages were removed.

## Hardware & BOM

| Part | Notes |
|---|---|
| Main board | LCDWiki ES3N28P (ESP32-S3 N16R8, 2.8" ILI9341 320×240 no touch, ES8311 audio + onboard speaker) |
| CAN transceiver | SN65HVD230 module (TX IO14 / RX IO21; remove the 120Ω termination jumper) |
| GPS | ATGM336H BeiDou dual-mode + external antenna (9600 baud, 3.3V power) |
| Temperature | DS18B20 (IO2, 4.7kΩ pull-up, cabin temperature) |
| Power | Mini560 buck module, 5V (OBD pin 16 +12V through a 2A fuse) |
| Page button | 12mm self-reset metal button (IO3) |
| Case | 3D-printed 3-piece shell + base + tilt piece; 6 STL files in `case/` (incl. assembly preview) |

Full list: 14 items, **¥135.49** paid (printing ~¥20–30 extra) — see [BOM_EN.md](BOM_EN.md). **No supercapacitor**: power cuts at ignition off, and a cranking voltage dip may reboot the board once. That is the current design.

## Wiring

![Wiring 1: power + CAN (v11, no capacitor)](docs/接线图-图一-供电CAN.png)

![Wiring 2: peripherals](docs/接线图-图二-外设.png)

Key points: OBD pin 16 +12V → 2A fuse → Mini560 → 5V; pin 4 ground; pin 6 CAN-H (green), pin 14 CAN-L (blue). GPS must be powered from 3.3V, never 5V. Disconnect car power before plugging in USB to flash. Full wiring and assembly: [docs/接线图_EN.md](docs/接线图_EN.md), [docs/装配步骤.md](docs/装配步骤.md) (Chinese).

## Quick Start

> **Two ways**: (1) Prebuilt firmware — download the zip from [Releases](https://github.com/rossi9380/qashqai-obd-gauge/releases), unzip `merged-binary.bin`, flash it at `0x0`: `esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash 0x0 merged-binary.bin` (bootloader / partition table / assets are merged in). (2) Build from source below (5 files):

1. Buy the parts from [BOM_EN.md](BOM_EN.md); wire and assemble per the wiring diagrams.
2. Install ESP-IDF **6.1** ([official docs](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/get-started/); 5.x is not supported) and build:

   ```bash
   source $IDF_PATH/export.sh
   python3 scripts/build.py es3n28p-gauge
   ```

   The first build downloads managed components (a few hundred MB, needs network, takes a while); incremental builds are fast.
3. Flash all 5 files — **do not skip the assets partition** (wake-word model + fonts live there; without it voice wake silently fails):

   ```bash
   idf.py -p /dev/ttyACM0 flash
   # or manually with esptool (addresses match partitions/v2/16m-gauge.csv):
   esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash \
     0x0      build/bootloader/bootloader.bin \
     0x8000   build/partition_table/partition-table.bin \
     0xd000   build/ota_data_initial.bin \
     0x10000  build/xiaozhi.bin \
     0x810000 build/generated_assets.bin
   ```
4. Power on: ~6 s self-test. Serial console is USB CDC at 115200; send `HELP`. Configure WiFi with `WIFICFG` (provisioning hotspot) or `WIFISAVE <SSID> <password>`.
5. In the car: plug into OBD, start the engine. Short-press switches pages, long-press 1 s wakes the voice assistant, long-press 3 s enters CAN-record / DTC-clear branches (see manual).

Host tests (no board needed): `bash tests/run_tests.sh`.

## Make It Yours

- **Which data a page shows**: page drawing in `main/boards/es3n28p-gauge/gauge/ui.cpp`, `vbpages.cpp`, `gt7themes.cpp`; data definitions in `gauge/data.h`.
- **PIDs / data sources**: OBD polling in `gauge/obd.cpp`, CAN broadcast decoding in `gauge/canbus.cpp`. Record with CAN listening first, then write the decoder.
- **Wake word (off by default)**: edit `main/boards/es3n28p-gauge/config.json` (remove `CONFIG_WAKE_WORD_DISABLED=y`, see Manual 5.2), rebuild, and **re-flash the assets partition**.
- **Voice server**: `CONFIG_OTA_URL` in `main/Kconfig.projbuild` (defaults to the upstream XiaoZhi service); firmware rebuild only.
- **Default weather city**: `kDefaultLat/kDefaultLon` in `gauge/netfetch.cpp` (Beijing by default); firmware rebuild only.
- **Your own home service**: fetch in `netfetch.cpp`, fill `HomeSnapshot`, feed the XiaoZhi page — see the manual.

## Known Issues (honest list)

- **This version still needs on-car verification**: the redesign (King long-strip pure black, GT3 circular-dot RPM bar, new Simple/GPS layouts; Arc II redesign reverted) is flashed to the board with read-back verified and bench SHOT frames checked, but has not completed a road test. The previous version was verified at idle on the real car (OBD/CAN/gear/doors). Verified and unverified are kept separate; no guarantees.
- **GPS fix**: a real fix has been achieved (13 satellites used, antenna flat facing the sky); cold start waits for ephemeris download, hot start and track/compass road behaviour still to be verified.
- **Boot reboot loop fixed (bench-verified)**: the wake-word engine is now built before networking starts, with a heap gate and backoff retry instead of rebooting; 20 cold boots with zero restarts on the bench. Long-term in-car use still to be observed.
- **Deep sleep**: 5 minutes after engine-off the board deep-sleeps (GPS/LCD/RGB/amplifier powered down; timer wake is silent); door/button/timer wake paths are implemented but not yet verified in the car. A lost OBD/CAN link alone never triggers sleep — fresh zero RPM + zero speed + low voltage evidence is required.
- **Clock**: GPS/network dual-source with fallback; `--:--` when neither is available. Stored DTCs with the MIL off show as stored codes, not an active fault.
- **R-03 serial issue shelved**: USB CDC serial debugging is occasionally flaky; diagnostics page keeps the counters. It does not affect in-car use; reopen the serial port or reset and retry.
- **Voice needs network**: conversation and voice tools depend on a XiaoZhi server and in-car WiFi (e.g. a mobile hotspot). Offline, only the gauge and local alarms work. Voice tools are wired in code but not fully road-tested.
- **This version, road-test pending**: no false triggers from music, long-press background replies without page switching, silent warm-up completion (2 min or 60 °C), no reboot on mobile WiFi, screen-off 10 min after engine-off, deep-sleep wake, voice/track — bench/host verified, not yet road-verified.
- **Home card unconfigured**: shows no home data by default. Controlling home lights etc. is **not** implemented — do not treat it as a feature.
- **No supercapacitor**: instant power-off at ignition off, no delayed shutdown. Trip-distance-gated values (e.g. average consumption) showing `--` while parked is normal.

## FAQ

**Is this open source?**
The source is public: free for personal use and tinkering. The gauge's own parts are under a noncommercial license (PolyForm Noncommercial) — commercial use (selling units, kits, or paid services) needs the author's prior consent. The upstream Xiaozhi framework is MIT. See "License & Credits" below.

**My car isn't a Qashqai. Can I just download the firmware?**
No. This firmware was developed on a Nissan Qashqai J11 (2017, 2.0L + CVT) and needs an ESP32-S3 display board plus a CAN module plugged into the OBD port. Other cars (e.g. VW ID.7 EVs) use completely different CAN protocols and data, so it would read nothing. Porting means re-adapting the protocol for your car — the code structure is there to learn from, and issues about ports are welcome.

**Will it work on another Qashqai?**
Same-platform J11 cars will likely read standard OBD data, but it has only been verified on the 2017 2.0L + CVT. Anything it can't read shows `--` — never fake data.

**What does it cost to build?**
About ¥135 in parts; see the [BOM](BOM_EN.md).

**Find it useful?**
A ⭐ Star is the biggest support — the goal is 100 stars and every one counts.

## Support / Donate

If this project helps you, a coffee for the author is welcome (WeChat Pay / Alipay QR codes, any amount):

<p>
  <img src="docs/donate-wechat.png" alt="WeChat Pay donation QR" width="220">
  <img src="docs/donate-alipay.png" alt="Alipay donation QR" width="220">
</p>

## License & Credits

Author: **by: Douyin search Asai / by：抖音搜索啊赛 / rossi9380** (https://github.com/rossi9380). The gauge firmware, pages, CAN/OBD decoding, case, and documentation are the author's own work; the firmware UI shows no attribution in normal use.

Dual licensing (see [LICENSE](LICENSE) and [NOTICE](NOTICE)):

- **Gauge-specific work** (`main/boards/es3n28p-gauge/`, `case/`, `docs/`, README/MANUAL/BOM, gauge host tests): [PolyForm Noncommercial 1.0.0](LICENSE-PolyForm-Noncommercial). Personal, hobby, research, and other noncommercial use is free; **commercial use (selling devices, kits, or paid services) requires prior written permission from the author (Douyin search Asai / 抖音搜索啊赛 / rossi9380)** — commercial licensing contact: zft93809380@gmail.com, or via GitHub / an issue in this repository. Redistribution must keep the copyright and Required Notice.
- **Upstream framework**: built on [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32); upstream code remains under its original [MIT](LICENSE-MIT) license and is not affected by the noncommercial terms above.
- Releases up to v2.5.5 were MIT as a whole and that grant cannot be revoked for copies already obtained; dual licensing applies from the first release after v2.5.5.

GT3/Retro layouts were redrawn from GT7 theme source values.
