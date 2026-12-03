# Tests

## Offline communication regression tests

`python -m unittest tests.stop_guard tests.communication_guard tests.power_boost tests.session_readiness -v`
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

Session-readiness cases also run the production charging-topic routing
(`wb_charging_command.cpp`) and the read half of the status poll. Not covered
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

The same native runner also compiles the real shared HTTP/MQTT command planner
and resume interlock. Cached planner inputs are stubbed; state classification
uses the real guard and ArduinoJson. Scenarios cover a 59-second delayed resume,
duplicate ON/resume commands after the override clears, stop during pending
resume, rejected/lost/invalid acknowledgments, unresolved transitions (including
clock wrap), failed stops, queue-admission planning without side effects, and
ordinary MAX/Plus start/stop plans. The `m3-f09-*` scenarios replay the
commissioned M3-F09 sequence (verified locked START, app STOP, override) with
status, power and policy readings arriving in different orders.

It also compiles the production `src/wb_charge_control.cpp` unchanged: actual
queue admission, cancellation generation, request execution, preflight reads,
resume, stop, and operator recovery. Only FreeRTOS primitives, the BLE transport,
cached getter inputs, and the clock are stubbed. Deterministic FIFO queues and
callbacks immediately before and after the production dispatch commitment
reproduce STOP and expiry at that boundary, STOP during preflight and in-flight
writes, and stale override flags after charging is
confirmed. Recovery tests require operator confirmation and two matching fresh
readings; they reject invalid/active/changed status, revoke timed-out recovery,
retain pending stops, and reject old ON commands even after recovery completes.
Regular-queue rejection leaves the cancellation generation unchanged; even a
rejected duplicate STOP invalidates older positive requests.
These tests exercise orchestration, not just isolated state-machine decisions.
They do not emulate NimBLE, ESP32 task scheduling, or the charger's firmware.
No packages are installed or hardware contacted.

Additional admission scenarios cover 15-second positive-command expiry
(including 32-bit clock wrap, a full wrap period, and expiry during preflight),
disconnect during claimed STOP preflight and dispatch, disconnect invalidation,
reconnect without replaying old STARTs, offline and queue-saturated priority
STOP, duplicate STOP admission, lost ACK followed by repeated STOP and delayed
status, and MAX/Plus and legacy Zentri STOP-to-START paths. The
transport is simulated; these tests do not establish physical charging safety.

Delayed-START regressions admit STOP after the production dispatch commitment
but before simulated transport submission, for both normal START and resume.
They cover lost START acknowledgment, disconnect before STOP admission, STOP
acknowledgment followed by two Paused samples and delayed Charging, rejection of
later positive commands, and no repeated STOP toggle. The race latch survives
observations and timeouts. Explicit recovery only reads state, requires its
second matching sample, and cannot replay positives admitted while blocked.
Changed status, timeout and a newer STOP revoke recovery without clearing the
latch. Existing normal MAX/Plus STOP-to-START tests remain unrestricted when
charging was observed before STOP admission.

Policy-resume orchestration scenarios cover acknowledged resume followed by
delayed Power Boost approval (`st=10`), waiting for schedule (`st=3`), and waiting
for solar (`st=18`). They require two fresh post-ACK `r_lse.control_mode=0`
observations, reject malformed/error/invalid-mode readings, ignore cached
override changes, accept late policy confirmation, and keep successful policy
waiting distinct from unresolved execution and physical charging. Duplicate ON,
STOP before/during/after policy confirmation, a policy pause after charging,
explicit recovery, and policy-only MQTT updates while charging are covered.
The `st=2` preflight cases assert an actual `s_cmode` attempt, acceptance only
after its ACK, and fail-closed rejection/lost-ACK handling without `w_cha`.
Ordinary start remains independent of policy-resume confirmation.

These are synthetic charger replies, not hardware evidence that every firmware
accepts `s_cmode` at `st=2` or uses identical policy fields. The real BLE poller
supplies fresh live-session samples at its existing cadence; native tests drive
the production policy-observation hook rather than emulating the radio poll loop.
The current `WB_ASYNC_WEB=0` headless build has no HTTP recovery endpoint:
operator recovery is available over MQTT, not the live HTTP test suite.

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
