# Tests

## Offline communication regression tests

`python -m unittest tests.stop_guard tests.communication_guard tests.power_boost tests.desired_state -v`
runs every native suite without a broker, gateway or charger. The communication tests
compile production `bapi.cpp` and `wb_mqtt_transport.h`, using the existing
ArduinoJson and PubSubClient dependencies and minimal host Arduino/socket shims.
They do not install dependencies or modify the libraries.

BAPI cases cover exact/missing/wrong/invalid IDs, delayed previous replies,
duplicates, canceled/timed-out windows, timer wrap, responses during writes, and
fragmented/coalesced JSON. MQTT cases run the real PubSubClient connect,
subscribe, callback and reconnect paths against scripted socket bytes. They
cover retained deliveries on every command surface, QoS 1, multi-byte packet
lengths, matching/rejected/wrong/missing SUBACKs, short writes, live first-command
buffering, handshake timeout/wrap, and bounded-buffer rejection.
Session-observation cases exercise unknown/invalid samples, model-specific
status mappings, link and MQTT invalidation, boot-relative sequencing, and
independent status and realtime timestamps, partial and malformed realtime
fields, raw session markers and the JSON contract. They do not prove physical
continuity or physical lock enforcement.

The MQTT session/buffering logic is production code, but the broker and TCP are
simulated, as is NimBLE in the charge-orchestration tests. Broker ACLs, charger
response-ID compatibility and physical completion still require supervised
hardware checks. Other Python modules below target a live gateway and are not
part of the offline/native command.

Desired-state cases (`tests/desired_state.py`) are described below. Not covered
natively: the topic dispatch and PubSubClient publication in `wb_mqtt.cpp`, the
pending-publication ring, delivery order at a broker, and the caching and
normalisation half of `_pollStatus`.

## Offline stop-guard regression tests

`python -m unittest tests.stop_guard -v` compiles and exercises the actual
`src/wb_stop_guard.cpp`, using real ArduinoJson and a minimal host-only Arduino
String shim. No gateway or charger is contacted. Requires a native `g++`
compiler (or a compatible compiler command in `CXX`) and ArduinoJson headers
already present in `.pio/libdeps/*/ArduinoJson/src`. Alternatively, set
`ARDUINOJSON_INCLUDE` to an existing ArduinoJson `src` directory.
Temporary binaries are removed after the run; the tests install nothing.

On Windows with Ubuntu WSL and `g++` installed:

```powershell
$linuxRoot = (wsl -d Ubuntu-24.04 --exec wslpath -u $PWD.Path).Trim()
wsl -d Ubuntu-24.04 --cd $linuxRoot --exec python3 -m unittest tests.stop_guard -v
```

Cases cover valid states and the 0.5 kW boundary, malformed/error/incomplete
responses, missing or invalid fields, recent suppression, and the original
Pulsar's windows-only exception. A valid state requires a nonnegative integer
`r.st`; optional `r.cp` must be a finite, nonnegative numeric float value.
A non-null `error` always makes a state unreadable, even alongside a valid `r`.
Missing `error` and explicit `error:null` both permit state validation; neither
can make missing/invalid `r.st` or `r.cp` readable. The null-error cases are
synthetic compatibility tests, not evidence of a real charger's response format.

Set `WALLBOX_SANITIZE=1` to build every native suite with
`-fsanitize=address,undefined` (no recovery):

```powershell
wsl -d Ubuntu-24.04 --cd $linuxRoot --exec env WALLBOX_SANITIZE=1 python3 -m unittest tests.stop_guard tests.communication_guard tests.power_boost tests.desired_state -v
```

## Offline desired-state tests

`python -m unittest tests.desired_state -v` compiles the production
`wb_desired.cpp` (contract parsing, acceptance, lease, `decide`),
`wb_charge_control.cpp` (executor glue and legacy one-shot commands),
`wb_charging_command.cpp`, `wb_cmd.cpp` and `wb_session_observation.cpp`
against a scripted BLE shim (`tests/native/wb_ble.h`). Unit cases cover
duplicate/stale/foreign/old-controller deny messages, release, lease expiry
across timer wrap, `decide()` for every status class, reduction precedence,
the 90 s start block and the guarded repeated STOP.

`tests/contract_v2_vectors.json` holds deterministic cross-component vectors
(state before, message, expected result/reason/state); the same file is run
against the Home Assistant publisher/parser. Executor scenarios replay the
6 December 2026 incident, cancellation during Power Boost waiting (`st` 10),
unplugged locked `st` 6, a positive superseded at the dispatch commitment, a
repeated STOP, a managed boot, BLE loss and stale status, the managed refusal
of legacy paths, and release. `sizes` checks the worst-case observation and
response against the MQTT buffer. These are synthetic charger replies; they do
not emulate NimBLE, FreeRTOS scheduling or charger firmware.

## Live integration tests

Live integration tests run against a real ESP32-S3 gateway over the
network. They use `requests` and assume the gateway is reachable at
the env-var-configured IP with web auth credentials.

## Setup

```bash
pip install requests websocket-client paho-mqtt
export WB_GATEWAY=http://192.0.2.1    # your gateway IP, no trailing slash
export WB_AUTH_USER=admin
export WB_AUTH_PASS=...                # OTA password from /info or serial log

# Only needed for tests.longevity.TestMqttCommandStorm (otherwise skipped):
export WB_MQTT_BROKER=broker.local:1883
export WB_MQTT_USER=...
export WB_MQTT_PASS=...
export WB_MQTT_PREFIX=wallbox          # optional; default is "wallbox"
```

Run an individual suite:

```bash
python -m unittest tests.api_command_async -v
python -m tests.hardening
python -m tests.ui_surface
```

Or sweep everything:

```bash
python -m unittest tests.api_command_async tests.edge_cases tests.longevity -v
python -m tests.ui_surface && python -m tests.hardening
```

## Why integration over unit

The blocking-call behaviour these tests verify is observable only
when wired against a real BLE+MQTT+WiFi stack. Unit-testing
`WallboxBLE::enqueueRequest` in isolation would mock the queue
plumbing and miss the very races the refactor is trying to remove.
The tests double as a regression harness during the multi-step
2.7.0 refactor.

## Test files

- `api_command_async.py` (13 tests) — exercises `/api/command`
  request/response semantics, latency bounds, 202 + `command_status`
  poll path, sync escape hatch, baseline contract. Anchors the
  2.7.0 refactor (see `docs/plans/2.7.0-api-command-async.md`).
- `edge_cases.py` (13 tests) — parallel correlation under concurrency
  (proves the response map + xTaskNotify don't cross wires under
  6-way burst), URL clamps and garbage inputs, token bucket /
  queue overflow recovery. Found a real `?wait=0` regression
  during 2.7.0 development that the baseline tests didn't catch.
- `longevity.py` (4 tests) — 90-second memory soak with periodic
  burst (heap_free stability), WebSocket resilience under HTTP
  load (chunked-wait pump verification), MQTT command storm
  (opt-in via WB_MQTT_* env vars; verifies the Step-8 fire-and-
  forget path doesn't drop bursts).
- `hardening.py` (script, not unittest) — reusable burst + soak
  harness with a background charger-monitor thread that polls
  `r_dat` to verify the EVSE itself stays healthy throughout
  the test. Per-step regimen during the 2.7.0 refactor.
- `ui_surface.py` (18 probes) — mirrors every read-path BAPI
  fetch the web UI's JS makes. Catches GUI-contract drift that
  the API-only tests miss (e.g. a server change that returns a
  different JSON shape than the modal's `.then()` handler expects).

## What they DON'T do

- They don't OTA-flash. Build + flash via PlatformIO before running.
- They don't reset gateway state. Failing tests can leave retained
  MQTT messages or NVS state in odd shapes — re-flash if a test
  pollutes the device.
- They don't reach BLE-radio behaviour. A wedged BLE link will fail
  these tests with timeouts; that's not a test bug.
