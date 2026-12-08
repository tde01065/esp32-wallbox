<p align="center">
  <img src="docs/branding/logo.png" alt="Wallbox Gateway" width="600">
</p>

# ESP32 Wallbox BLE Gateway

> **Local BLE → MQTT gateway for Wallbox Pulsar chargers — MAX, MAX Pro, Plus, Pro, and the original Pulsar. Full Home Assistant control with zero cloud, in ~$15 of hardware.**

<p align="center">
  <img src="docs/screenshots/dashboard.png" alt="Wallbox Gateway dashboard" width="320">
</p>

[![Build](https://img.shields.io/github/actions/workflow/status/botts7/esp32-wallbox/build.yml?branch=main&label=build)](https://github.com/botts7/esp32-wallbox/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/botts7/esp32-wallbox?color=4fc3f7)](https://github.com/botts7/esp32-wallbox/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Stars](https://img.shields.io/github/stars/botts7/esp32-wallbox?style=flat&color=yellow)](https://github.com/botts7/esp32-wallbox/stargazers)
[![PlatformIO](https://img.shields.io/badge/PlatformIO-ESP32--S3-orange)](https://platformio.org/)
[![Home Assistant](https://img.shields.io/badge/Home%20Assistant-MQTT%20Discovery-blue)](https://www.home-assistant.io/)

✓ **No cloud** · talks BLE directly to your charger
✓ **HA Energy dashboard** ready — lifetime kWh sensor wired
✓ **~30 entities** auto-discovered (start/stop, schedules, eco-smart, halo, current limit…)
✓ **Self-hosted web UI** — dashboard, weekly heatmap, daily charging totals, CSV export
✓ **OTA updates** with rollback, captive-portal first-boot

> **Disclaimer:** Independent open-source project. Not affiliated with, endorsed by, or connected to Wallbox Chargers SL. Use at your own risk; modifying charger settings may void your warranty.

### Compatibility

**Chargers:** Pulsar MAX, MAX Pro, Plus (including pre-6.11 firmware, via a legacy schedule-write fallback), Pulsar Pro, and the original (Zentri) Pulsar. Reads work across all of them; a few writes are firmware-specific (see below).

**Boards:** any ESP32-S3. A board **with PSRAM** is recommended (e.g. ESP32-S3-WROOM-1/1U N16R8, S3-DevKitC-1) — no-PSRAM boards run but have tighter heap headroom under sustained load. The classic ESP32-WROOM (`esp32dev`) is also built and supported. A wired-Ethernet build is available for Waveshare ESP32-S3-ETH / POE-ETH (WIZnet W5500) boards — it frees the 2.4 GHz radio for BLE and is hardware-validated on the POE-ETH (#59), and releases ship an `esp32s3-eth` binary so wired gateways update from HA like the others. Its stock SPI pins fit the ESP32-S3-ETH / POE-ETH; for a board wired differently, build from a **new** PlatformIO env rather than editing the pins in place (see `platformio.ini`), so HA never offers it the stock-pin image.

**Known limitation:** charger **lock/unlock** does not yet work on pre-6.11 Pulsar Plus firmware — `w_lck` is accepted but no-ops, and the exact parameter the official app uses isn't known yet (#47). Everything else (status, start/stop, current, schedules, eco-smart) works on that firmware.

### Recent releases

- **3.2.21** — **charging switch/status no longer flickers off on a transient charger blip.** A single spurious "Waiting for Car"/"Paused" poll mid-charge used to flap the entity for a full 10 s; the gateway now confirms a Charging→not-charging transition with an immediate re-read before reporting it (#47).
- **3.2.20** — **charging start now works when schedule/Eco-Smart paused** (start also clears the override, so it no longer self-reverts after ~10s), and **Resume Schedule is idempotent** (a redundant press can no longer interrupt an active charge). Both HTTP and MQTT paths (#47).
- **3.2.19** — **BLE response parser can no longer grow without bound after a framing desync.** A stray or dropped byte on a marginal link could permanently desync the parser so it accumulated every subsequent byte, exhausting internal heap (worst on the Plus/BGX async-notification path, seen as `/api/status` stalls / entity flapping ~every 15 min). The buffer is now capped and resyncs. All models; well-formed responses unaffected.
- **3.2.18** — **many concurrent web-page loads can no longer exhaust heap and wedge the gateway.** Big pages (dashboard/info/sessions, ~13 KB each) are hard-capped at 3 in flight (excess get a 503 + Retry-After), so several open wall-panels/tabs plus the HA pollers can't collapse memory and starve `/api/status`.
- **3.2.17** — **charge-log history no longer resets when the ring fills.** The NVS string that stores the ring is limited to ~4 KB, so past ~58 intervals the write failed and the log wiped; it now trims oldest by serialised size (self-limits ~54 intervals) so it can never overflow.
- **3.2.16** — **fixes entities periodically flapping to `unavailable`** under HA polling: the JSON API path now streams responses (no double-copy), the heavy endpoints back off under heap pressure so `/api/status` is never starved, and `/api/charge_log` no longer duplicates its ring. Internal-heap exhaustion, so it affected big-PSRAM boards too. Also closes a charge-log `store()` data-loss window.
- **3.2.15** — **per-phase L1/L2/L3 grid power** shown under House Power on the dashboard for 3-phase / Power Boost meters (#51); BAPI status **code 19** labelled "Connected (No Current)" (#9).
- **3.2.14** — **Grid Energy sensor read 10× too high** (#52): `r_sta.grid` is in Wh, not the 10-Wh unit its siblings use, so the cumulative Grid Energy was 10× over (confirmed on both Plus and MAX Pro). Divided by 1000 now; the per-session sensor was always correct.
- **3.2.13** — **schedule writes on pre-6.11 Pulsar Plus** (#50): firmware without `s_sch` now falls back to the legacy packed `w_sch` (format decoded on-device), so add / edit / delete work. Plus **command-source logging** (#26): every state-changing `/api/command` records its origin, so a stray external write is traceable.
- **3.2.12** — **authenticated writes on PIN-protected chargers** (#47): the gateway adopts the charger-reported Bluetooth passcode on connect, so lock / current / schedule writes are no longer silently no-op'd when no PIN was configured.
- **3.2.11** — **House Power** now sums all three phases (was showing L1 only on 3-phase meters) (#51).
- **3.2.10** — schedule days + next-charge computed in the **charger's local timezone**; the "Schedules / Eco-Smart paused" signal keys off the real control mode, not the green-energy flag.
- **3.2.9** — `/api/status.board` reports the real build target so HA OTA picks the right asset; releases attach a classic ESP32-WROOM (`esp32dev`) OTA binary.
- **3.2.8** — **Dynamic Power Sharing toggle no longer corrupts the config**
  (#181): `s_psh` is a whole-record replace, so the toggle now replays the full
  record (min current / group count survive) instead of zeroing the omitted
  fields. Plus a **bounded MQTT reconnect** (#4) — a broker/DNS outage can no
  longer stall the main loop (4 s connect + cached broker IP; loop-max capped
  ~4 s instead of ~15 s per attempt).
- **3.2.7** — **classic ESP32-WROOM (`esp32dev`) build target** (#154) alongside
  the S3; sync/async `/api/command` handler dedup (#179); quieter MQTT logs
  (#31); charge-log moved to its own NVS namespace.
- **3.2.6** — **boot-time WiFi recovery** (#182): the gateway retries the
  configured WiFi from AP mode instead of getting stuck on the portal after a
  router reboot.
- **3.2.5** — Eco-Smart mode remap (#38) + dynamic max-charging-current control
  (#39).
- **3.2.4** — Pulsar Plus (Max BLE stack): **Stop** + **Lock** fixes.
- **3.2.0-beta.1** *(pre-release — testers)* — **charge-interval capture**:
  the gateway records each real charge burst (cp>0) with per-burst energy +
  solar split into an NVS ring, exposed via `GET /api/charge_log` + status
  fields + 2 new MQTT entities (**Last Charge Burst**, **Recorded Charge
  Bursts**). Lets the HA add-on bill time-of-use cost in the *actual* charge
  window instead of at plug-in time. Builds on the 3.2 charge-reminder +
  control-owner work. [Download / OTA →](https://github.com/botts7/esp32-wallbox/releases/tag/v3.2.0-beta.1)
- **3.0.4** — heap-pressure relief (#103): `/info`, `/dashboard` and
  `/sessions` now serve a small shell + a build-time-gzipped body from
  PROGMEM instead of building a big String per request, raising the
  heap-min watermark from ~15 KB to ~43 KB on a busy gateway.
- **3.0.3** — Home Assistant MQTT fixes (#14): the timezone select now
  covers all major IANA zones (e.g. `Europe/Amsterdam` was missing), and the
  per-session green/grid energy sensors use `total_increasing` so HA stops
  rejecting them.
- **3.0.2** — fixes a post-OTA stale-page problem: HTML pages now send
  `Cache-Control: no-store` (browsers/PWAs were caching old JS after an
  update), open tabs auto-reload when the gateway's firmware version
  changes, and schedule-delete feedback is now honest (row stays until the
  charger confirms; clear success/error/timeout toasts).
- **3.0.1** — schedule **delete** now works (was silently broken — uses
  the charger's native `clr_sch` array form); a real one-click **web
  installer** at [botts7.github.io/esp32-wallbox](https://botts7.github.io/esp32-wallbox/)
  (Chrome/Edge, no esptool); one-click **Compatibility Report** (Info →
  Tools) for mapping new charger models; `r_lse` live-session sensors
  (per-session solar vs grid kWh split, surplus power); heap-watermark
  diagnostics on `/info`; boot overlay no longer gated on the BLE link.
- **3.0.0** — async webserver everywhere (10-step migration);
  WebSocket push channel for live dashboard state at `ws://host/ws`;
  4-step **setup wizard** at `/setup` for first-time onboarding;
  tabbed `/config` and `/info` pages; companion **HA Add-on**
  (sidebar dashboard + controls + OTA upload) and **HA Integration**
  (`custom_components/wallbox_gateway`, no MQTT broker needed);
  schedule writes finally work after silent breakage since v2.1.0;
  MQTT discovery migrated to HA Core 2026.4+ `default_entity_id`
  schema; power-flow card on the dashboard; hourly charger-clock
  auto-sync.
- **2.8.0** — `/settings` page transmitted bytes cut ~2.4× via build-
  time gzip; smart tripwire ring on /info shows recent long loop
  iterations so you can tell a one-off from a recurring pattern
- **2.7.0** — async BLE request queue: HA commands and
  `/api/command` no longer block status updates; WiFi reconnect
  moved off the main loop (`wb_net` module); event-driven, never
  polling; chunked-wait pump keeps MQTT + WS alive during BAPI
  roundtrips. New `?wait` / `?sync` / `/api/command_status` API
  surface (documented below). Comprehensive live test suite
  (api_command_async + edge_cases + longevity + hardening +
  ui_surface) under `tests/`
- **2.6.1** — protocol auto-detect for Pulsar MAX FW 6.11.26+
  (dual-char BLE switchover)
- **2.6.0** — one-publish-per-tick HA discovery (bounds
  `loop_max_ms` under broker outages); diagnostic-category
  entities for HA
- **2.5.x** — persistent CSRF token across reboots; web-auth
  rate-limit polish

Full history in [CHANGELOG.md](CHANGELOG.md); upcoming work in
[docs/ROADMAP.md](docs/ROADMAP.md).

## More screenshots

| Sessions / Heatmap | Home Assistant |
|---|---|
| ![Settings](docs/screenshots/settings.png) | ![HA Device](docs/screenshots/ha-device.png) |

## Why this exists

The Wallbox app requires cloud connectivity for everything — even pressing "start charging" goes
through their servers, adds latency, and breaks when the internet is down. This gateway talks
**directly to your charger over Bluetooth**, giving you:

- **Instant response** (no cloud round-trip)
- **Works offline** (internet down? gateway still works)
- **Private** (nothing leaves your local network)
- **Scriptable** (full MQTT API for automations)

## Architecture

```
Home Assistant  ◄──MQTT──►  ESP32 Gateway  ◄──BLE (BAPI)──►  Wallbox Charger
```

The ESP32 sits within Bluetooth range (~10m) of your charger, maintains a persistent BLE
connection, and bridges BLE commands to MQTT with full Home Assistant auto-discovery.

### Two valid architectures — pick the one that fits

This project takes the **smart-gateway** route: the ESP32 runs the full BAPI
protocol + BGX bridge handling + status / control / discovery and publishes to
your MQTT broker. There's also an alternative community path that uses an
**HA Bluetooth Proxy** (any ESPHome-based ESP32 with `bluetooth_proxy`) +
[`jagheterfredrik/wallbox-ble`](https://github.com/jagheterfredrik/wallbox-ble)
as a Python HA custom component — in that model the proxy is a dumb radio
relay and HA itself does the BLE talking.

|  | This gateway | HA BLE Proxy + wallbox-ble |
|---|---|---|
| Protocol implementation | C++ on ESP32 | Python in HA |
| MQTT broker | Used | Not used |
| Survives HA being offline | ✓ keeps publishing | ✗ |
| Standalone (no HA needed) | ✓ | ✗ |
| Multi-charger | future (v3.0) | trivial — one proxy can see many |
| Upgrade path for new BAPI methods | firmware OTA | Python update |
| Diagnostic surface | telnet, `/api/logs`, GATT dump in firmware | HA logs |

Both work; choose based on whether you want the gateway to be self-contained
(this project) or HA-centric (the proxy path).

## Features

### Live monitoring
- Charging power (kW), current per phase (A), session energy (kWh)
- Total lifetime energy from the charger's MID meter
- Mains voltage, whole-house power consumption
- Charger status (Ready / Plugged In / Charging / Scheduled / etc.)
- BLE signal strength
- **Charge-interval capture (v3.2)** — records each real charge burst
  (when charging *actually* happened, not plug-in time) with per-burst
  energy + solar/grid split, persisted across reboots, exposed via
  `GET /api/charge_log`. Lets consumers bill time-of-use cost in the real
  charge window, and powers the add-on's schedule-aware cost.

### Control
- Start / stop / pause / resume charging
- Lock / unlock charger socket
- Adjust max charging current (6-32A slider)
- Reboot charger

### Settings
- Charge schedules with day/time/power/energy limits (full UI editor)
- Auto-lock configuration (enable + timeout)
- Eco Smart solar charging modes (Off / Solar+Grid / Full Green)
- Power sharing, phase switching
- Halo LED brightness
- OCPP configuration (URL, charger ID, password)
- Timezone selection
- Weekly sessions heatmap

### Home Assistant integration
- 30+ auto-discovered entities (sensors, switches, numbers, selects, buttons)
- **HA MQTT Discovery toggle** (Config → Advanced, v3.2+): on by default. Turn
  **Off** if you add the charger to HA via the **HACS Integration** instead —
  avoids duplicate entities; the gateway then clears its MQTT entities cleanly
- Pick **one** entity source — MQTT discovery **or** the HACS Integration. The
  HA **Add-on** is a dashboard panel only (no `homeassistant_api`), so it
  creates no entities and never duplicates
- Proper native HA types (Eco Smart = select dropdown, Auto Lock = switch, etc.)
- Diagnostic-category entities (loop_max_ms, heap_free, reentry tripwire,
  rate-limit tokens etc.) collapse into a separate HA card so the main
  device view stays clean — since v2.6.0
- HA toggles are non-blocking on the gateway main loop (commands enqueue
  through the BLE async queue) — since v2.7.0; status updates keep
  flowing while a command is in flight
- Dynamic `sw_version` reported via discovery so HA shows your exact
  firmware build
- Energy Dashboard compatible
- Charge-reminder + charge-log entities (v3.2): **Next Scheduled Charge**
  (timestamp), **Plug-In Reminder** (binary), **Last Charge Burst** (kWh),
  **Recorded Charge Bursts** — all auto-discovered, same data also on
  `/api/status` for the HACS integration
- Time-of-use cost tracking examples in [HA docs](docs/HOME_ASSISTANT.md)

### Web UI
- Dark-themed responsive dashboard
- 4-page navigation: Dashboard, Settings, Config, Info
- PWA installable ("Add to Home Screen" on mobile)
- Toast notifications, inline editors, loading spinners

### Admin
- Captive portal AP mode for first-boot setup
- Web config UI with NVS persistence
- OTA updates (web upload + ArduinoOTA)
- Dual partition table with automatic rollback on failed updates
- mDNS: `http://wallbox-gw.local` — rebound automatically on every
  WiFi reconnect so service-discovery clients always see the right IP
- Optional web authentication (rate limiting + lockout)
- CSRF protection on state-changing endpoints — token persists in NVS
  across reboots so a logged-in browser session survives a firmware
  update without re-auth
- Connection Diagnostics on /info: latched `loop_max_ms`, recent-events
  smart tripwire (last 8 long iterations with timestamps so you can
  tell a one-off from a recurring spike), BLE / MQTT / WiFi reconnect
  counters, NVS-persisted disconnect-event history across boots

## Compatible Chargers

| Model | Status |
|---|---|
| **Pulsar MAX** (FW 6.11.16 and earlier) | ✅ Fully tested |
| **Pulsar MAX** (FW 6.11.26+) | ✅ Working in v2.6.1+ — at this firmware Wallbox switched MAX to the dual-char BLE protocol that previously only shipped on Plus/Copper/Quasar; the gateway auto-detects the mismatch on connect and adopts the right protocol family without a reboot |
| **Pulsar Plus** | 🟡 Active prep, looking for testers |
| **Copper SB**, **Commander 2**, **Quasar / Quasar 2** | ⚪ Untested — reports welcome |

See **[COMPATIBILITY.md](COMPATIBILITY.md)** for the full matrix including
gateway-board recommendations, BLE signal-strength thresholds, and how to
contribute a report. The BAPI protocol is shared across Wallbox models;
where the BLE radio differs (u-blox / Nordic / Zentri etc.) the gateway
exposes UUID overrides in Config → Advanced.

**Want to add your charger to the supported list?** Open an issue using
the [`pulsar-plus-compat`](https://github.com/botts7/esp32-wallbox/issues/new/choose)
template (works for any model — just fill in your details) or post in
[Discussions](https://github.com/botts7/esp32-wallbox/discussions).

## Hardware

- **ESP32-S3** dev board (recommended) or any ESP32 with BLE 4.2+
  - [ESP32-S3-WROOM-1U-N16R8](https://www.espressif.com/en/products/modules/esp32-s3) with IPEX antenna = best range
  - ESP32-S3-DevKitC-1 = easiest (built-in antenna)
- USB-C cable for initial flashing (OTA thereafter)
- 5V USB power supply (any phone charger works)

No wiring, sensors, or peripherals needed — just the ESP32.

## Quick Start

### 🪄 One-click install (Chrome / Edge)

Plug the ESP32-S3 in via USB, then open the web installer and click
**Install**. The browser handles erase + flash of all three files at the
correct offsets — no terminal, no esptool, no manual offsets.

### 👉 [Open the Wallbox Gateway web installer](https://botts7.github.io/esp32-wallbox/)

> Needs desktop **Chrome** or **Edge** (Web Serial). Safari / Firefox can't
> flash — see [INSTALL.md](INSTALL.md) for other options.

After flashing:

1. Connect to WiFi AP `WallboxGW-Setup` (password `wallbox123`)
2. Open `http://192.168.4.1/` in a browser
3. Configure WiFi, MQTT, BLE address (tap **Scan** to find your charger)
4. Save & Reboot → gateway appears at `http://wallbox-gw.local/`

### Other install methods

See **[INSTALL.md](INSTALL.md)** for:
- Browser-based flashing with [esptool.spacehuhn.com](https://esptool.spacehuhn.com) (Safari / Firefox)
- Command-line `esptool.py` (automation, scripts)
- Build from source with PlatformIO
- **Recovering a board that won't boot**

### After first-boot setup

- Dashboard: `http://wallbox-gw.local/` (or the IP shown in Config page)
- Future updates via **OTA**: open `/ota` and upload the new firmware
  `.bin` only — no need to re-flash bootloader / partitions
- HA entities appear automatically under device "Wallbox Pulsar MAX"

## Home Assistant Setup

See [docs/HOME_ASSISTANT.md](docs/HOME_ASSISTANT.md) for:
- Complete entity list
- Dashboard YAML examples
- Automation recipes (solar surplus charging, charge complete alerts, off-peak scheduling)
- Time-of-use cost tracking with `utility_meter` (2-tier, 4-tier, seasonal)
- Energy Dashboard configuration

## Security

### BLE Security

Most Wallbox chargers ship with **no BLE PIN set** — anyone within ~10m of your charger can
control it. The gateway will warn you about this on the dashboard.

**To secure BLE**:
1. Open the Wallbox app, Settings → Security, set a PIN
2. In gateway Config → BLE → enter the same PIN
3. Gateway will auto-authenticate on each connection

### Web UI Security

Optional username/password authentication (Config → Web Security):
- Rate limiting: 1s delay per failed login
- 30s lockout after 5 failures
- CSRF tokens on all state-changing endpoints
- HTTPS not supported (ESP32 limitation — keep on trusted LAN)

### OTA Security

- ArduinoOTA password protected — defaults to `wb-XXXXXX` (last 6 hex of MAC, shown in serial log on boot). If a web auth password is set, that's used instead.
- Web OTA validates firmware magic byte before writing
- Smart rollback: firmware only validated after WiFi reconnects successfully
- BLE paused during OTA for reliable upload

## Troubleshooting

### BLE not connecting

**"Charger not visible — out of range or asleep"**
- Charger may be in sleep mode. Touch the keypad or plug in a car to wake it.
- RSSI weaker than -80 dBm = unreliable. Move ESP32 closer (even 2m makes a huge difference).
- If your ESP32 has an IPEX connector, ensure the external antenna is firmly seated.

**"Connection failed (RSSI -XX)"**
- Signal is borderline. Move closer or use external antenna.
- PC Bluetooth may be holding a connection. Disable BT on your PC to test.

### HA entities show "Unavailable"

- Gateway marks entities offline after 60s of BLE disconnect
- Check `http://wallbox-gw.local/` — if BLE bar is red, charger is out of range
- Restart HA MQTT integration if entities don't reappear within 2 minutes

### Can't reach `wallbox-gw.local`

- mDNS doesn't work on all devices (especially Android Chrome without DNS-SD)
- Use IP address directly — the gateway shows it on boot in serial and in HA as `Gateway IP` sensor
- Best fix: DHCP reservation on your router for a permanent IP

### Web UI shows cached old version

- Hard refresh: `Ctrl+Shift+R` (desktop) or clear site data in phone browser
- Gateway uses boot-time version query string to bust cache on new firmware
- Service worker purges cache on every install

### OTA upload "No response"

- ESP32 is busy with BLE command. Retry — should work on second attempt.
- Check serial: if BLE is actively connecting, wait 30s and retry.

## MQTT Reference

### Published Topics

| Topic | Content | Interval |
|-------|---------|----------|
| `wallbox/status` | r_dat response (power, current, session energy) | 10s |
| `wallbox/realtime` | r_sta response (detailed status, lock, phases) | 30s |
| `wallbox/settings` | Merged settings (auto lock, eco smart, etc.) | 30s |
| `wallbox/response/meter` | r_dca response (voltage, house power, lifetime energy) | 10s |
| `wallbox/response/gateway` | Gateway diagnostics (IP, uptime, heap, RSSI) | 60s |
| `wallbox/availability` | `online` / `offline` | 30s + on change |

### Command Topics

The optional M3 diagnostic observation contract, its limitations and the
supervised hardware commissioning plan are documented in
[`docs/session-observation.md`](docs/session-observation.md). It does not
provide a physical session identity or enforce authorization.

| Topic | Payload | Action |
|-------|---------|--------|
| `wallbox/cmd/charging` | `start` / `stop` | Start/stop charging; also `{"action":"start","id":"..."}` for [correlated results](docs/session-observation.md#charging-command-results) |
| `wallbox/cmd/current` | `6`-`32` | Set max current (A) |
| `wallbox/cmd/lock` | `lock` / `unlock` | Socket lock |
| `wallbox/cmd/reboot` | `1` | Reboot charger |
| `wallbox/cmd/autolock_enable` | `1`/`0` or `ON`/`OFF` | Auto lock switch |
| `wallbox/cmd/autolock_time` | `60`-`600` | Lock timeout (seconds) |
| `wallbox/cmd/eco_mode` | `Off` / `Solar + Grid` / `Full Green (Solar Only)` | Eco Smart mode |
| `wallbox/cmd/eco_power` | `0`-`100` | Solar target (%) |
| `wallbox/cmd/power_sharing` | `1`/`0` | Dynamic power sharing |
| `wallbox/cmd/power_boost` | `read` / `enable` / `disable` | Power Boost (DLM), typed and verified; see below |
| `wallbox/cmd/phase_switch` | `1`/`0` | Phase switching |
| `wallbox/cmd/halo` | `Off` / `Low` / `Medium` / `High` | LED brightness |
| `wallbox/cmd/timezone` | `Australia/Sydney` (any IANA zone) | Set timezone |
| `wallbox/bapi` | `{"met":"r_dat","par":null}` | Raw BAPI command |

### Power Boost (DLM) control

`<base>/cmd/power_boost` accepts exactly `read`, `enable` or `disable`
(case-insensitive, no whitespace, non-retained). Any other payload, including
the numeric values this topic used to forward raw to `w_hsh`, is rejected
without BLE traffic. Raw writes remain possible only through the unchanged
diagnostic `<base>/bapi` topic. There is no current-limit setting: the gateway
never chooses the limit.

Each accepted request runs once, in the existing BLE queue:

1. Fresh `r_hsh` read. On the verified charger the sign is the activation and
   the magnitude the configured limit (`16` enabled, `-16` disabled;
   [`CHARGER_QUIRKS.md` §7](docs/CHARGER_QUIRKS.md#7-power-boost--dlm-r_hsh--w_hsh)).
   Only an integer with magnitude 6–100 A and no `error` is a known state.
   These are parser plausibility bounds, not verified charger limits: only
   16 A is physically verified, 6 A is the charging minimum and 100 A leaves
   room above a 63 A reading reported elsewhere. Anything else (including 0)
   is `unknown` with `out_of_range`; it is never clamped.
2. `enable`/`disable` only: if the fresh read already matches, nothing is
   written. Otherwise one `w_hsh` with the same limit and the requested sign
   (`16` or `-16` above). Never 0, never a value from an older read.
3. Fresh `r_hsh` readback on the same BLE connection, after the write. It
   must show the requested activation **and exactly the written limit**.
   Otherwise the observed state is reported and nothing more is written.

Each BAPI call waits at most 2 s; there are no retries.

**STOP latency.** A STOP takes priority in the queue, but it cannot interrupt
a BAPI call that is already in flight. The sequence checks for a pending STOP
before each of its BAPI calls and ends there (`preempted`, or `unconfirmed`
with `stop_pending` after a write). A STOP therefore waits for at most one
Power Boost BAPI call: its BLE write plus up to 2 s for the reply. This is the
same kind of wait as any other queued request (raw `bapi` calls wait up to
5 s by default). The reply is a
non-retained JSON on `<base>/response/power_boost`:

```json
{"request":"enable","result":"verified","reason":null,"written":16,
 "power_boost":{"state":"enabled","limit_a":16,"age_ms":0}}
```

| `result` | Meaning | Written? |
|---|---|---|
| `observed` | `read`: fresh known state | no |
| `unchanged` | already in the requested state (fresh read) | no |
| `verified` | write returned `r:0` **and** the post-write readback matches | yes |
| `read_failed` | first read missing, malformed, error or out of range | no |
| `preempted` | STOP pending (`stop_pending`) or BLE lost (`link_lost`) before the write | no |
| `write_failed` | write reply missing or not `r:0`; `power_boost` shows the readback | maybe |
| `unconfirmed` | write `r:0` but readback missing, stale, with another activation or limit, or skipped for a STOP | maybe |
| `rejected` | `invalid_payload`, `ble_disconnected` or `busy` (queue full); `power_boost` is null | no |

Only `verified`, `unchanged` and `observed` are evidence of the configuration.
`reason` names the failure (`no_response`, `malformed`, `error_response`,
`out_of_range`, `write_not_acknowledged`, `readback_mismatch`, `limit_mismatch`,
`stale_readback`, `link_lost`, `stop_pending`). After `write_failed` or
`unconfirmed` the charger may or may not have changed: send `read`, or check
the Wallbox app. MQTT is QoS 0, so a missing reply means unknown.

**State and freshness.** `<base>/response/gateway` (and `/api/status` when
HTTP is enabled) carries:

| Field | Value |
|---|---|
| `chg_power_boost_state` | `enabled`, `disabled` or `unknown` |
| `chg_power_boost` | configured limit in A, or `null` when unknown |
| `chg_power_boost_age_ms` | ms since that `r_hsh` reply, or `null` |

The state is read at every BLE (re)connect and by each typed request; it is
not polled. It is `unknown` while BLE is down, after a reconnect until the new
connection's read succeeds, after a failed or malformed read, and from the
moment a write is sent until a readback succeeds. A change made in the Wallbox
app is seen only at the next read; use `age_ms` to judge freshness.

**Compatibility.** `chg_power_boost` used to be the raw signed `r_hsh` with
`-1` meaning unknown, so `-1` could not be told apart from a disabled value. It
is now the unsigned configured limit or `null`. The HA "Power Boost Limit"
sensor shows unknown instead of `-1`/`0`, and a new "Power Boost" sensor shows
`enabled`/`disabled`. A consumer that sent numbers to `cmd/power_boost` now
gets `rejected`/`invalid_payload` and must use `enable`/`disable`. Known
consumers: the HACS integration's disabled-by-default "Power Boost limit"
diagnostic sensor reads `chg_power_boost` from `/api/status` (null becomes
unknown; a disabled charger now shows the limit instead of a negative value).
No Home Assistant package, template or automation used `chg_power_boost` or
`cmd/power_boost` when this changed.

Verified physically only on a Pulsar MAX Pro, firmware 6.14.7, with raw BAPI
commands. The typed sequence itself has not yet run on hardware, and other
models or firmware may differ. Before relying on it: read, disable and enable
once under supervision, comparing with the Wallbox app; confirm that DLM limits
current under household load after re-enabling; and confirm the state stays
the same across a gateway restart and a BLE reconnect.

### Starting from a manual/schedule override

MQTT `cmd/charging=start` and HTTP `action=start` share the same behavior.
When the manual override is active, start queues only `s_cmode {"mode":0}`:
it returns control to the charger's schedule/Eco-Smart policy, **not a forced
manual charge outside that policy**. No `w_cha 1` follows the acknowledgment.
An ordinary start with no override and no pending resume keeps its existing
fresh-state start/stop guard.

A resume acknowledgment reports `status=accepted`, `resume=pending`,
`policy=unconfirmed`, and `charging=pending`. This confirms the command's
acknowledgment, not that the override has cleared or power is flowing.
Only two consecutive validated **fresh post-acknowledgment** `r_lse` polls
with integer `r.control_mode=0` confirm the policy change. A missing/invalid
reading or active override resets the unconfirmed sample sequence; cached
`schedulePaused()` changes are never confirmation. The existing approximately
30-second live-session polling cadence is unchanged.

Confirmed policy with no charging reports `resume=policy-waiting`,
`policy=confirmed`, `charging=pending`, and `status=ok`, not an error.
Power Boost/current allocation, schedule windows, and solar availability may
legitimately delay charging for hours. This state does not time out into
`unresolved`, and duplicate ON/Resume commands remain blocked: policy success
does **not** release the toggle safety guard or force manual charging.
The gateway does not infer a specific waiting reason from `control_mode`.

Physical charging is reported only from validated fresh `r_dat` showing
`st=1` or at least 0.5 kW. It is independent of policy confirmation:
`resume=charging` can still have `policy=unconfirmed`. Later policy confirmation
is also published if charging began first. When a policy-confirmed charging
session settles paused again, it returns to policy waiting rather than
enabling a start toggle.

After two minutes **without policy confirmation or physical charging**, the
diagnostic becomes `unresolved`; this means the outcome cannot be verified,
not that zero power itself proves failure. Late fresh policy confirmation
can resolve it without charging. Command errors and lost acknowledgments
remain `failed` until physical charging or explicit recovery establishes a
safe outcome; policy samples alone cannot manufacture a missing acknowledgment.
A previously confirmed policy is retained across missing reads, but a fresh
explicit `control_mode=1` revokes that confirmation. If that resume was never
physically verified (no fresh `r_dat` showing charging since it was sent), the
revocation makes it `unresolved`. If it was verified and later stopped
externally (for example from the Wallbox app), the revocation returns the
interlock to `idle` once two consecutive fresh settled readings (`st=4` or
`st=0` with `cp=0`) show it stopped, with no unsettled, failed or unreadable
status poll or BLE disconnect in between; until
then it stays `policy-waiting` with `policy=unconfirmed`. A later explicit start
is then admitted without `recover_resume` (M3-F09). No timer or policy reading
automatically sends a fallback `w_cha` or a new start.

Confirmed charging makes repeated Resume/ON idempotent even if the cached
override flag is still set. A fresh actively charging session is never stopped
just to execute Resume. `st=2` (waiting for car/negotiation) alone neither proves
charging nor that the override cleared: the gateway attempts `s_cmode {"mode":0}`
without a defensive stop, and reports acceptance **only if that command was
actually acknowledged**. If the charger rejects this at `st=2`, the failure is
reported and interlocked; there is no automatic retry, stop, or start toggle.
Ordinary nonpaused starts also retain a pending transition after their single
guarded start write, so an immediate STOP cannot be lost during negotiation.

Positive charge requests expire 15 seconds after admission using a 64-bit
monotonic clock. The BLE task commits a positive dispatch under the same short
lock as STOP admission, checking expiry, connection and cancellation there.
A STOP admitted before that commitment cancels it; a command committed first
is treated as in flight. The lock is released before BLE I/O, so a STOP or
disconnect can occur between commitment and the actual transport call; an
already committed command cannot be recalled. A BLE disconnect invalidates
queued start/resume requests, which cannot run after reconnect.
MQTT retained deliveries are rejected before command handling, including
`cmd/#` (charging, resume and recovery), raw `bapi`, and `config/pin`. A small
Client adapter exposes the incoming MQTT retain bit without changing
PubSubClient. Retained command deletion is not used: a successful QoS 0 publish
cannot prove that the broker authorized deletion. State and discovery remain
retained; HA discovery explicitly sets command `retain: false`.

Each MQTT reconnect uses a clean session and verifies all three subscription
IDs and successful SUBACKs before declaring availability online or dispatching
commands. Live commands arriving before SUBACK are buffered (up to six); buffer
overflow is reported as busy, not silently treated as accepted. Failed writes,
rejected/mismatched SUBACKs, or a five-second subscription timeout disconnect
closed. No buffered command is carried into another MQTT session.

MQTT 3.1.1 forwards a newly published retained message to an already subscribed
client with RETAIN cleared. That live delivery is indistinguishable from an
ordinary command and is allowed; its retained replay on reconnect is rejected.
A publisher/bridge that republishes an old command as a new non-retained message
also cannot be detected without command IDs/timestamps and protocol changes.
Keep command retain disabled in all controllers; use MQTT 3.1.1 broker semantics.

BAPI requests contain a top-level numeric `id`; replies must echo that exact ID
within the active response window. Mismatched, duplicate, timed-out, ID-less or
unsolicited replies cannot complete a request. Fragmented and coalesced JSON
responses are handled independently. Wire IDs are not reused across BLE
reconnects in one boot. Firmware that omits/changes the response ID fails closed
with timeouts rather than falling back to uncorrelated acknowledgments.
Correlation proves which request a reply belongs to, not physical completion.
IDs and interlocks remain RAM-only: reboot-era delayed replies and charger-side
pending operations are not durably correlated across an ESP32 reboot.

STOP uses a separate priority slot, including when BLE is disconnected or the
regular queue is full. It cancels older queued start/resume requests; a further
STOP while the slot is occupied is rejected as busy without replacing the
pending request. Commands already in flight cannot be preempted. Bytes already
handed to BLE cannot be recalled; an explicit stop during a write or resume
retains a stop intent. A STOP whose preflight or dispatch fails before a write
is retained as `stop-unsent`; after reconnect, fresh charger observations and
a fresh preflight are required before any toggle. If the link remains up after
an unreadable preflight, it waits for reconnect or an explicit STOP retry.
Legacy Zentri status cannot safely guard a deferred toggle or a STOP racing an
unresolved START, so those cases are reported unconfirmed without a write.
Legacy recovery is not supported by the gateway. If the
charger has not started yet, no stop toggle is sent to its paused state. When a fresh status
shows a started session, the normal stop guard applies the stop once. A STOP
skipped because the fresh status shows no started session writes nothing,
replies `not-charging` and does not by itself change the interlock; unless the
interlock already holds a STOP intent, none is kept, so a controller must repeat
STOP if charging starts later (see
[the 6 December 2026 incident](docs/incident-2026-12-06-skipped-stop.md)). A failed
or unconfirmed stop blocks starts rather than automatically retrying a toggle.
Once a STOP write has been committed but its result is ambiguous, even a
repeated STOP cannot automatically re-arm a toggle: deliberate recovery is
required. Acknowledgment alone does not confirm physical stopping.
Without an unresolved earlier committed START, an acknowledged stop requires
two consistent fresh zero-power paused/unplugged readings to release its
interlock, not just one transient status.
If STOP is admitted before a committed START/resume has been observed charging,
admission latches delayed-START recovery under the dispatch lock. This includes
STOP after a lost START acknowledgment or a disconnect. The first STOP remains
eligible for the existing fresh-state guard; acknowledgment means submitted,
not physically completed. Two settled readings then report `recovery-required`,
not unrestricted `idle`. Later charging, policy confirmation, reconnects,
timeouts and repeated STOPs cannot release that latch or re-arm a STOP toggle.
START/resume remains blocked until deliberate operator recovery succeeds.
Replies distinguish STOP `requested`, `submitted`, and `observed-stopped` and
include `earlier_start: unresolved` and `recovery: required` for the raced case.
`observed-stopped` records settled observations, not proof that no delayed action
remains or a guarantee of the current physical state.
For legacy Zentri, the corresponding settled states are `st=0` or `st=2`;
its reported power may be synthesized from status, not independently measured.
The interlock is RAM-only, survives BLE reconnects, and resets on gateway reboot.
For a failed/unresolved transition, inspect charger state/policy in the Wallbox
app rather than repeatedly issuing ON or rebooting to bypass the interlock.

#### Deliberate recovery

For `failed`, `unresolved`, `stop-unresolved`, `stop-unsent`, `stop-failed`, or
`recovery-required`, first reconcile
the physical charger using the Wallbox app: cancel pending charging/resume,
leave it paused (`st=4`) or unplugged **and unlocked** (`st=0`), and stop
external controllers from issuing commands. Release gateway BLE temporarily if
the app needs the link. A locked charger reports `st=6` even with no vehicle,
and `st=6` is not eligible for recovery.

For a charger left stopped and locked (`st=6`):

1. Verify it is stopped: zero power and phase currents, and locked.
2. Withdraw any charging request and disarm the external controller. A
   controller that stays armed may lock the charger again as soon as it is
   unlocked.
3. Physically disconnect the vehicle.
4. Unlock the charger in the Wallbox app.
5. Verify fresh `st=0` and zero power.
6. Confirm recovery (below) **once**.
7. Verify `resume_state=idle`, `recovery_required=false` and `start_ready=true`
   in `<base>/session_observation`, on a later status sample too.
8. Lock the charger before reconnecting the vehicle.
9. Re-arm the controller only after checking a fresh baseline.

Rebooting the gateway is not a recovery step. Only after verifying that no
resume is outstanding, explicitly confirm recovery:

- MQTT: `<base>/cmd/recover_resume` with payload `confirmed`
- HTTP, **only in configurations with the HTTP server enabled**:
  `/api/command?action=recover_resume&value=confirmed`

The current `WB_ASYNC_WEB=0` **headless configuration does not expose the HTTP
recovery endpoint** (nor `/api/status`); use MQTT recovery and response topics.
The shared HTTP command semantics apply when that server is enabled, not as an
alternative reachable endpoint in this headless build.

Confirmation is an operator attestation, not a bypass of state validation.
The gateway sends no charging command for recovery: it requires a fresh
`r_dat` with `st=4` (paused) or `st=0` (unplugged), and an explicit numeric
`cp=0`. It then reports `reconciling` and requires a second, matching fresh
reading from a later status poll. Missing/invalid power, waiting (`st=2`),
charging, a changed settled state, or lost status revokes the attempt and keeps
the previous safety latch (and any pending stop). A reconciliation timeout
also revokes the attempt; it never grants permission to start.

Recovery cancels older queued positive requests, and ON requests submitted
while interlocked cannot run later just because recovery completes. A new
explicit start is required afterward. Legacy Zentri status codes are not
eligible for this recovery mechanism. Two zero-power readings alone do not
prove that charger firmware has no delayed operation; this is why the operator
must reconcile/cancel it first. No automatic retry of `w_cha` is introduced.

`/api/status.charging_resume` (when HTTP is enabled) exposes `idle`, `pending`, `charging`,
`unresolved`, `failed`, `stop-pending`, `stop-unresolved`, `stop-unsent`, `stopping`, or
`stop-failed`, plus `reconciling`, `policy-waiting`, and `recovery-required`.
MQTT publishes transitions and policy-confirmation updates on `<base>/response/charging`, and
command replies on `<base>/response/<met>`; `<base>` is the gateway's configured
`wallbox/<device-id>` prefix. A queued STOP reports pending, not physical
success. If STOP admission fails with `busy`, the new request was not accepted;
an earlier STOP remains pending, and older positive requests are invalidated.
HTTP `202` means queue acceptance only; even a completed
HTTP `200` resume acknowledgment does not mean power is flowing.

### HTTP `/api/command` query parameters (since 2.7.0)

The gateway also exposes a direct BAPI passthrough at
`GET /api/command?action=bapi&met=<method>&par=<value>` which the
web UI uses internally and external scripts can drive directly.
Two query knobs control sync vs async behavior:

| Param | Range | Default | Effect |
|-------|-------|---------|--------|
| `wait` | `0`-`8000` ms | `5000` | How long the gateway waits for the BAPI response inline. On completion within the window: `200` + response body. On timeout: `202` + `{"id":N,"status":"pending"}`. |
| `wait=0` | | | Pure async — return `202` immediately, response will be published to `wallbox/response/<met>`. |
| `sync` | `0`/`1` | `0` | `sync=1` preserves the pre-2.7.0 byte-for-byte blocking shape (use only if your client can't handle 202). |

Poll a pending async response:

```
GET /api/command_status?id=<reqId>
```

Returns:
- `200` + body — response landed
- `202` + `{"id":N,"status":"pending"}` — still in flight
- `410 Gone` — `id` is from a different gateway boot or never issued
- `400` — missing or zero `id`

Backward compatibility: existing scripts that don't pass `?wait` or
`?sync` continue to work unchanged; the `5000` ms default matches the
pre-2.7.0 `sendCommand` internal timeout.

## Development

### Project structure

```
esp32-wallbox/
├── src/
│   ├── main.cpp              # Setup, loop iteration tracker, OTA admission, telnet log
│   ├── wb_ble.cpp            # BLE client (NimBLE), BAPI framing, async request queue
│   ├── wb_mqtt.cpp           # MQTT bridge, one-publish-per-tick HA auto-discovery
│   ├── wb_web.cpp            # 4-page web UI + REST API + chunked-wait pump
│   ├── wb_ws.cpp             # WebSockets server (live status / meter / BLE push)
│   ├── wb_net.cpp            # Event-driven WiFi reconnect + mDNS rebind (2.7.0)
│   ├── wb_config.cpp         # NVS config manager
│   ├── wb_diag.cpp           # Reconnect counters, smart tripwire ring, loop-max gate
│   ├── wb_health.cpp         # OTA validation, boot-history persistence
│   ├── wb_ota_history.cpp    # Persisted last-N OTA attempts
│   ├── wb_log.cpp            # Serial + telnet ring buffer for /api/logs
│   ├── wb_watchdog.cpp       # FreeRTOS task watchdog wiring
│   └── bapi.cpp              # BAPI protocol method constants + helpers
├── include/                  # Public headers, one per src/ module
├── docs/
│   ├── HOME_ASSISTANT.md     # HA integration guide
│   ├── ROADMAP.md            # Living backlog with release targets
│   ├── LOVELACE_CARD.yaml    # Drop-in HA dashboard card
│   ├── plans/                # Per-task implementation plans
│   └── screenshots/
├── tests/                    # Live integration tests (run against a real gateway)
│   ├── api_command_async.py  # 13 tests — /api/command contract + latency
│   ├── edge_cases.py         # 13 tests — parallel correlation, URL clamps, backpressure
│   ├── longevity.py          # Memory soak, WS resilience, MQTT command storm
│   ├── hardening.py          # Reusable burst + charger-monitor harness
│   └── ui_surface.py         # 18 probes mirroring every UI BAPI fetch
├── tools/
│   └── ble_monitor.py        # Serial diagnostic tool
├── scripts/
│   ├── version.py            # PIO pre-script: bake git-describe into WB_VERSION
│   └── precompress_settings.py  # PIO pre-script: gzip /settings body → PROGMEM
├── partitions_ota.csv        # Dual OTA partition table
└── platformio.ini            # Build config (ESP32-S3 + OTA env)
```

### BAPI Protocol

The BAPI (Bluetooth API) protocol uses JSON over BLE GATT:

```
Request:  EaE | length(1B) | JSON | checksum(1B)
Example:  EaE\x20{"met":"r_dat","par":null,"id":1}\x09

Response: Raw JSON (no framing)
Example:  {"id":1,"r":{"L1":0,"L2":0,"L3":0,"cp":0.0,"cur":32,...}}
```

See `include/bapi.h` for all 70+ method names (r_dat, r_sta, w_cha, w_mxI, s_alo, s_ecos, etc.)

### Tools

- `tools/ble_monitor.py` — Parse serial output, show scan success rate, response times,
  and disconnects. Usage: `python ble_monitor.py --port COM4`
- Importable as module: `from ble_monitor import WallboxMonitor`

### Tests

Live integration tests run against a real gateway over the network — see
[tests/README.md](tests/README.md) for setup. Quick start:

```bash
pip install requests websocket-client paho-mqtt
export WB_GATEWAY=http://wallbox-gw.local
export WB_AUTH_PASS=...    # only if web auth is enabled
python -m unittest tests.api_command_async tests.edge_cases tests.longevity -v
python -m tests.ui_surface && python -m tests.hardening
```

The suite covers the async `/api/command` contract, URL edge cases,
parallel correlation, memory soak, WebSocket resilience, MQTT command
storm (opt-in), and every BAPI fetch the UI makes.

## Contributing

Contributions welcome! Please:
1. Open an issue first to discuss significant changes
2. Follow existing code style (C++ follows Arduino conventions)
3. Test on actual hardware before submitting PR
4. Update CHANGELOG.md with your change

### Contributors

- [@benvanmierloo](https://github.com/benvanmierloo) — BLE SMP pairing for
  newer Wallbox firmware (≥ 6.11.26), telnet log server
  ([#1](https://github.com/botts7/esp32-wallbox/pull/1))
- [@peter-mcc](https://github.com/peter-mcc) — Tester reports that drove
  the loop-max-ms tripwire, MQTT reconnect-grace gate, and the 2.6.0
  one-publish-per-tick HA discovery refactor
- [@mvanlijden](https://github.com/mvanlijden) — Field report
  ([#11](https://github.com/botts7/esp32-wallbox/issues/11)) of the
  MAX-at-6.11.26 protocol-family mismatch that became the 2.6.1 auto-
  detect fix

## Related Projects

- [Official HA Wallbox integration](https://www.home-assistant.io/integrations/wallbox/) —
  cloud-based, covers session cost / billing history. Complements this gateway (local vs. cloud).
- [`jagheterfredrik/wallbox-ble`](https://github.com/jagheterfredrik/wallbox-ble) — HA
  component for local BLE control of the Pulsar **Plus** (sibling to this project).
- [`jagheterfredrik/wallbox-mqtt-bridge`](https://github.com/jagheterfredrik/wallbox-mqtt-bridge) —
  Runs **on the Wallbox itself** (requires rooting). 1 Hz polling via internal Redis, no
  BLE. Supports Pulsar Plus / Copper SB. Different trade-off than ours: faster updates,
  but you have to root the charger.

## License

MIT — see [LICENSE](LICENSE).

"Wallbox" and "Pulsar" are trademarks of Wallbox Chargers SL. This project is not
affiliated with, endorsed by, or connected to them in any way.
