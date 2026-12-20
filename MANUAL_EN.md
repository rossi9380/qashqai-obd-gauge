# Qashqai OBD Gauge · User Manual

Author: by: Douyin search Asai · by：抖音搜索啊赛 · rossi9380 | Noncommercial license; commercial licensing: zft93809380@gmail.com

> For anyone who picks up this project and wants to build one: what to buy, how to wire it, how to build and flash it, how to use each page, how to configure WiFi, and how to clear fault codes.
> [手册（中文）](MANUAL.md) · [README](README_EN.md) · [BOM](BOM_EN.md)

Applies to: 2017 Nissan Qashqai J11 (2.0L MR20DD + CVT, traditional key ignition). Other Qashqai years/trims and same-platform cars (X-Trail T32, etc.) share most of the OBD protocol, but the CAN-listen decode table may differ — verify before installing in another car.

---

## 1. What to Buy

Follow [BOM_EN.md](BOM_EN.md): 14 items, about ¥135.49 paid (plus ~¥20–30 for 3D-printing the case). The three core parts:

- **ES3N28P board** (ESP32-S3 N16R8, 2.8" screen, with speaker) — do not buy the touch version; this project doesn't use touch.
- **SN65HVD230 CAN transceiver** — do not substitute a TJA1050 (wrong voltage levels).
- **ATGM336H GPS module + antenna** — 9600 baud, antenna must be mounted outside.

Two screw warnings (**not verified to fit — check before assembling**): the M3×18 screws have a 7mm head, larger than the front panel's Ø6.0 countersink, so they will stick out; the M5×45 is a flat head + flange nut, not a wing nut. If the screws don't match the countersinks, change the screw spec yourself — don't force them.

**No supercapacitor**: this project's power supply has no capacitor hold-up. Power cuts immediately at ignition off; a voltage dip during cranking may reboot the board once, which is normal.

---

## 2. Wiring

Full diagrams: [docs/接线图_EN.md](docs/接线图_EN.md) — two diagrams:

- **Power + CAN**: OBD pin 16 +12V → fuse box (2A) → Mini560 → board 5V; OBD pin 4 ground; pins 6 CAN-H (green) and 14 CAN-L (blue) → SN65HVD230 → board IO14/IO21.
- **Peripherals**: GPS (TX→IO44, RX→IO43, 3.3V/GND via the IIC port), DS18B20 (IO2 + 4.7kΩ pull-up), 12mm page button (IO3).

Disconnect car power before wiring; disconnect car power before plugging in USB to flash. OBD pinout (looking at the OBD-II socket): top row 1–8, bottom row 9–16, pin 1 at top left, wide side of the trapezoid up. A multimeter should read ~12V between pin 16 and pin 4.

Assembly: [docs/装配步骤.md](docs/装配步骤.md) (Chinese); case design: [docs/外壳设计.md](docs/外壳设计.md) (Chinese) and the STL files in `case/`.

---

## 3. Building and Flashing

### 3.1 Environment

- ESP-IDF **6.1** ([official install guide](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/get-started/)). Not 5.x, not 6.0.
- The first build downloads managed components from `components.espressif.com` (~755MB, versions locked by `main/idf_component.yml` + `dependencies.lock`) and needs internet. `managed_components/` is not shipped with the repo.

### 3.2 How to Get It (source / Release route)

Two ways: (1) **Prebuilt firmware (easiest)**: download the zip from [Releases](https://github.com/rossi9380/qashqai-obd-gauge/releases), unzip `merged-binary.bin` (bootloader / partition table / ota_data / app / assets merged into one file), flash at `0x0`: `esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash 0x0 merged-binary.bin`. (2) **Build from source**: clone, build per 3.3, flash the 5 bin files at the addresses in 3.4.

### 3.3 Build

```bash
source $IDF_PATH/export.sh
python3 scripts/build.py es3n28p-gauge
```

Outputs in `build/`: `xiaozhi.bin` (app) and `generated_assets.bin` (voice models + fonts).

### 3.4 Flash (5 files — do not skip assets)

Type-C port, one-key auto-download:

```bash
idf.py -p /dev/ttyACM0 flash
```

Or manually with esptool:

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xd000 build/ota_data_initial.bin \
  0x10000 build/xiaozhi.bin \
  0x810000 build/generated_assets.bin
```

**Important**: `generated_assets.bin` (assets partition, 0x810000) must be flashed — without it the wake word has no model to load (voice wake silently fails; long-press wake still works). `idf.py flash` flashes it by default; don't skip it when flashing manually.

### 3.5 Host Tests (no board needed)

```bash
bash tests/run_tests.sh
```

These are host-side tests of the gauge logic (DTC table, GPS, fonts, self-test, etc.). They don't replace in-car verification.

---

## 4. Using Each Page

Switch pages with a short press of the 12mm button (12-page cycle incl. XiaoZhi and Diag, with a beep), or serial `PAGE n` (0–11).
Button gestures (physical 12mm button):

- **Short press**: next page.
- **Long-press 1 s** (hold 1–3 s, triggers on release): background voice assistant — no page switch, current gauge page stays, one beep plus a top banner (listening/thinking/not heard). Voice page-switch commands still work.
- **Long-press 3 s** (hold over 3 s): mode-dependent — toggles recording in CAN listen mode; in normal mode with fault codes present, clears DTCs (triple protection + data-freshness check); with no codes it does nothing. During self-test, long-press only exits self-test.

| Page | Name | Contents |
|---|---|---|
| 0 | King | Main gauge: pure-black background, long-strip info column on the left (speed/RPM/coolant/voltage/load/fuel/timing/runtime), big round tachometer on the right (0–8000, red zone from 6k), center character changes expression with RPM |
| 1 | Moto | Motorcycle-style gauge: RPM sweep arc + history curve (kept as-is) |
| 2 | Arc | Arc RPM band + data tiles (throttle pedal, etc.) |
| 3 | Arc II | Thick amber arc, clock + cabin temperature on top, RPM box beside speed, big voltage/run-time/avg-consumption bottom bar |
| 4 | Tach | Large avatar with four expressions following RPM + big RPM/speed |
| 5 | Health | Health status cards (old fuel slot now shows run time; unsupported slots show `--`) |
| 6 | GPS | Live track (auto aspect-fit) + mini compass rotating with heading, GPS vs OBD speed, heading/altitude/lat/lon, parking position distance/bearing, 2D/3D fix state, GPS/BeiDou per-constellation counts, HDOP, per-satellite signal bars, clock source; `--` without a fix |
| 7 | GT3 | GT racing style: 20 circular RPM dots on top (green→yellow→orange→red), twin bracket arcs tracking RPM, big center speed, 6 data cells |
| 8 | Retro | Retro-style dial |
| 9 | Simple | Six big cells: speed/RPM/coolant/voltage/load/intake temp, speed color-banded |
| 10 | XiaoZhi | Voice assistant page (Section 5) |
| 11 | Diag | System status & diagnostics (incl. 0x41F gear, 0x454 raw frame, MIL row) |

The old Circular / Radar pages were removed; this table is the current page order. Saved page numbers migrate automatically on upgrade.

**Power-on self-test**: about 6 seconds after power-on, the current page sweeps its values from 0 to full scale and back to real values (needle sweeps 0→8000→back). Readings aren't live during the self-test.

**Real-data rule**: unreadable data shows `--`. Never fabricated. With no ECU connected, all OBD values are `--`.

**Alarms**: warm-up (RPM >3000 within 60s of start) — 3 beeps per group; RPM >4000 — 4 beeps per group; coolant ≥110°C or voltage <12.2V / >15.5V for 3 seconds — 2 beeps per group. Only one alarm sounds at a time; priority RPM > safety > warm-up. A new fault code only shows a subtitle banner, no sound.

**Night brightness**: day/night by GPS time — 80% at night, 100% in daytime. Without GPS time it defaults to daytime brightness.

**Ignition-off farewell**: after switching off, a farewell screen shows for about 5 seconds (trip summary: distance/time/average consumption/max coolant temp), then the screen turns off.

---

## 5. XiaoZhi Page (Voice Assistant)

### 5.1 Default State

- **Wake word is disabled by default** (quiet mode; music will not false-trigger it). Long-press the page button for 1 second to talk in the background: beep plus top banner, current page stays. Automatic events (alarms, engine-off, warm-up) never speak or switch pages on their own. Warm-up completes at 2 minutes of running or 60 °C coolant, banner only.
- Weather card: public Open-Meteo API (no key needed); city from GPS position; a default city is used without a GPS fix (see 5.3).
- **The Home card shows "Not configured" by default**: it connects to nothing. To show data, connect your own service (see 5.4).
- Top bar: XiaoZhi online/offline, speed, RPM, date; left column: big clock, weekday, cabin temperature, sunset time.

### 5.2 Enabling / Changing the Wake Word (off by default)

Edit the `sdkconfig_append` in `main/boards/es3n28p-gauge/config.json`:

```json
"CONFIG_USE_CUSTOM_WAKE_WORD=y",
"CONFIG_CUSTOM_WAKE_WORD=\"ni hao xiao zhi\"",
"CONFIG_CUSTOM_WAKE_WORD_DISPLAY=\"你好小智\"",
```

- `CONFIG_CUSTOM_WAKE_WORD` is pinyin, syllables separated by spaces; `CONFIG_CUSTOM_WAKE_WORD_DISPLAY` is the Chinese text shown/spoken after waking.
- Rebuild, **and re-flash `generated_assets.bin`** (the wake model is packed in that file).
- The default config carries `CONFIG_WAKE_WORD_DISABLED=y` (wake word off, long-press background talk). For the default wake word, remove that line, add `CONFIG_USE_AFE_WAKE_WORD=y`, rebuild and re-flash assets; for a custom wake word use the three lines above. Note: music/conversation may false-trigger it once enabled.

### 5.3 Changing the Default City / Location

The weather code has a default latitude/longitude used when there is no GPS fix. Change the default coordinates in `gauge/netfetch.cpp` to your city and rebuild. The city name comes from a public reverse-geocode API (bigdatacloud, no key needed).

### 5.4 Connecting Your Own Service (Home Card)

The Home card's data source lives in `gauge_page_xiaozhi.cc` and `gauge/netfetch.cpp` and is currently a placeholder:

1. In `netfetchTask()` in `netfetch.cpp`, fetch your own service's data, fill a `HomeSnapshot` (fields in `gauge_page_xiaozhi.h`: lights on/off, room temperature, server status), and call `xiaozhiPageSetHome(h)` — the card then shows three data rows;
2. If your service returns different fields, adjust the `HomeSnapshot` fields and the rows in `drawHomeCard()`;
3. Never commit server addresses, accounts, or tokens into the code — put them in NVS or a config file; the repo only carries placeholders.

### 5.5 Voice Server

The voice session's server address is delivered by the OTA configuration; the default is the upstream XiaoZhi official address (`CONFIG_OTA_URL` in `main/Kconfig.projbuild`). If you run your own XiaoZhi server, change that address per the official XiaoZhi docs; use a separate server account, not someone else's configuration.

---

## 6. Customizing Data & Config

| To change | Edit | Rebuild scope |
|---|---|---|
| Which data a page shows / layout | `gauge/ui.cpp` (King/Moto/Tach/Simple), `gauge/vbpages.cpp` (Arc/Arc II/Health/GPS), `gauge/gt7themes.cpp` (GT3/Retro), `gauge/diagpage.cpp` (Diag); data structs in `gauge/data.h` | Firmware only |
| OBD PIDs polled | `gauge/obd.cpp`; check the SUP row on the Diag page first — unsupported slots showing `--` is normal | Firmware only |
| CAN broadcast signals (gear/doors) | `gauge/canbus.cpp`; record with `CANLISTEN` + `CANLOG` and calibrate before writing a decoder | Firmware only |
| Wake word | `main/boards/es3n28p-gauge/config.json` (5.2) | Rebuild + **re-flash assets** |
| Voice server | `CONFIG_OTA_URL` in `main/Kconfig.projbuild` (5.5) | Firmware only |
| Default weather city | `kDefaultLat/kDefaultLon` in `gauge/netfetch.cpp` (5.3) | Firmware only |
| Home-card data source | `gauge/netfetch.cpp` + `HomeSnapshot` in `gauge_page_xiaozhi.h` (5.4) | Firmware only |
| Fonts / character / cat assets | `gauge/font_cjk.h`, `gauge/font_cjk_gray4.h`, `gauge/assets.h`, `gauge/hud_faces.h` (generated files — do not hand-edit data) | Firmware only |

Rule of thumb: the wake-word model lives in the assets partition, so only wake-word (or upstream voice/font asset) changes require re-flashing assets. Everything else is a firmware rebuild + `xiaozhi.bin` (first flash still needs all 5 files).

## 7. Configuring WiFi

Two ways:

- **Provisioning mode**: send `WIFICFG` over serial; the board opens a provisioning hotspot. Connect your phone to `Xiaozhi-XXXX`, pick the WiFi and enter the password on the page; it connects after reboot. Only one WiFi is remembered; re-provision to change networks.
- **Direct serial write**: send `WIFISAVE <your SSID> <password>`; it is saved to NVS and auto-connects after reboot.

WiFi is only for networking (weather, voice, OTA). Without a network the gauge itself works normally; the XiaoZhi page just shows offline.

---

## 8. Clearing Fault Codes

Send `CLEARDTC` over serial. Triple protection:

1. Only available at speed 0 with ignition on and engine off; refused in any other state;
2. Codes + freeze frame are saved to the trip log automatically before clearing;
3. Codes are read back and verified after clearing.

**Warning**: clearing codes is not a repair; don't clear before an emissions inspection (it resets readiness monitors).

---

## 9. Serial Commands

Connect via USB-C, 115200 baud; send `HELP` for the full list. Common ones:

| Command | Description |
|---|---|
| `PAGE n` | Switch page (0–11; 9 = Simple, 10 = XiaoZhi) |
| `CANLISTEN` / `CANNORMAL` | Enter/exit CAN listen mode (listen-only) |
| `CANLOG` | Start/stop recording (in listen mode) |
| `CANEXPORT [name]` | Export a recording (empty = latest) |
| `CANLS` / `CANSTATUS` | List recordings / listen status |
| `CANMODE RAW\|DEC` | Raw frames / decoded mode |
| `CLEARDTC` | Clear fault codes (see Section 8) |
| `SETBIRTHDAY <month> <day>` | Save birthday to NVS (e.g. `SETBIRTHDAY 1 1`; `0 0` clears) |
| `GETBIRTHDAY` | Read the saved birthday (read-only) |
| `WIFICFG` / `WIFISAVE <SSID> <password>` | Provisioning mode / save WiFi |
| `GPSSTAT` | GPS reception stats (NMEA count/checksum errors/last-sentence age/fix/satellites/time) |
| `SHOT` | Export the current framebuffer (RGB565 320×240) |
| `FULLFLUSH` | Force a full-screen refresh (for mixed-page/black-block display issues) |
| `CLEANUP` | Manually clean up storage |
| `HELP` | This list |

---

## 10. Known Issues & Troubleshooting

Known issues (verified vs unverified, kept separate):

- **This version still needs on-car verification**: the redesign (King long-strip pure black, GT3 circular-dot RPM bar, new Simple/GPS layouts) is flashed with read-back verified and bench SHOT frames checked, but has not completed a road test. The previous version was verified at idle on the real car (OBD readings, CAN listening, gear 0x41F and door 0x454 decoding, turn-signal display).
- **GPS fix**: module and NMEA work, but the antenna must move outside the case, ceramic side horizontal to the sky, several minutes in the open. Inside the case/car it may never fix.
- **Boot reboot fixed (bench-verified)**: wake engine prebuilt before networking with heap gate + backoff; 20 cold boots, zero restarts. In-car long-term observation pending.
- **Deep sleep**: sleeps 5 min after engine-off; door/button/timer wake implemented, in-car wake not yet verified.
- **Shutdown summary** appears ~3 s after engine-off for 8 s. Clock is GPS/network dual-source. Stored DTCs with MIL off are labelled as stored codes. Long-press DTC clear asks for on-screen confirmation first.
- **R-03 serial issue shelved**: USB CDC serial debugging is occasionally flaky (Diag page shows USB counters); does not affect in-car use. Reopen the port or reset and retry.
- **Voice needs network, not fully road-tested**: wake/conversation/voice tools are wired in code but depend on a XiaoZhi server + in-car WiFi and have not had a full on-car acceptance test. Offline, gauge and local alarms still work.
- **Home card unconfigured**: shows "Not configured" by default; controlling home lights etc. is not implemented.
- **Average consumption `--`**: gated on trip distance; `--` while parked at 0 km is normal.

Troubleshooting:

- **All `--` after power-on**: OBD not connected. Check the OBD plug is seated, CAN wires on pins 6/14 are correct, and the ignition is ON (ACC may not be enough).
- **GPS shows satellite count but no fix**: the antenna must face the sky, at a window or outdoors; wait 1–3 minutes. No fix indoors is normal. GPS baud is 9600 — if changed, no NMEA sentences arrive at all (check the sentence count with `GPSSTAT`).
- **Wake word doesn't respond**: it is off by default — use long-press background talk. If you enabled it yourself, confirm `generated_assets.bin` was flashed (0x810000) and WiFi is connected.
- **One reboot right after cranking**: voltage dip from the starter motor; with no capacitor hold-up this is normal. It should be stable once the engine is running.
- **Ghosting / washed-out screen**: send `FULLFLUSH` for a forced refresh; if it persists, compare with the reference frames in `docs/screenshots/` to tell a display issue from a data issue.
- **No serial output after flashing**: the Type-C port is a USB CDC serial port; make sure the driver is installed and the baud rate is 115200. If reopening the port still shows nothing, press the RESET button (black, left of the USB-C port).

---

## Appendix: Documentation Index

| File | Contents |
|---|---|
| [README](README_EN.md) | Project intro, theme gallery, build steps |
| [BOM_EN.md](BOM_EN.md) | Bill of materials (English, 14 items) |
| [docs/接线图_EN.md](docs/接线图_EN.md) | Wiring diagrams + 2 PNGs |
| [docs/装配步骤.md](docs/装配步骤.md) | Assembly steps (Chinese) |
| [docs/试机步骤.md](docs/试机步骤.md) | Bench test steps (Chinese) |
| [docs/外壳设计.md](docs/外壳设计.md) | Case design, 3 pieces (Chinese) |
| [docs/UI定版规格.md](docs/UI定版规格.md) | Per-page UI specification (Chinese) |
| [docs/车载小智功能清单.md](docs/车载小智功能清单.md) | Feature list, incl. phase-2 plan (Chinese) |
| [docs/实现清单-v1.0.md](docs/实现清单-v1.0.md) | Phase-1 implementation list (Chinese) |
| [docs/待下单核对表.md](docs/待下单核对表.md) | Pre-order checklist (Chinese) |

---

## Author & License

Author: **by: Douyin search Asai / by：抖音搜索啊赛 / rossi9380** (https://github.com/rossi9380). Gauge-specific work (firmware, pages, CAN/OBD, case, documentation, screenshots) is under PolyForm Noncommercial 1.0.0: noncommercial use is free; commercial use requires the author's prior written permission (GitHub or an issue in this repository). The upstream xiaozhi-esp32 framework remains under its original MIT license. See `LICENSE`, `LICENSE-PolyForm-Noncommercial`, `LICENSE-MIT`, and `NOTICE` in the repository root. Releases up to v2.5.5 were MIT as a whole and cannot be revoked.
