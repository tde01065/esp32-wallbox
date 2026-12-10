# M3 session observation and commissioning

Integration direction and responsibilities are in
[ADR 0001](adr/0001-energy-manager-integration.md).

This is diagnostic groundwork, not connection-scoped authorization or an
energy-access interlock. It does not change commands, Power Boost, native
schedules, or manual operation. A sampled plug indication cannot detect a
disconnect and reconnect between polls. The charger may energize autonomously
before an external controller can act.

## MQTT contract, version 2

This section is the authoritative gateway → Home Assistant observation
contract. Control (`cmd/desired`, `response/desired`, executor) is in
[desired-state-contract.md](desired-state-contract.md).

### Topic and delivery

`<base>/session_observation`, where `<base>` is `wallbox/<haDeviceId>`.
Non-retained JSON, QoS 0. The gateway publishes the newest snapshot after a
status or lock sample, a BLE link change, an invalidation, a desired-state or
execution change or a Power Boost change. Deliveries may be dropped or
coalesced, `sequence` values are skipped, and the subscriber may miss
transitions. Neither availability nor a retained `car_connected` message
proves freshness.

### Representative payload

```json
{"version":2,"boot_id":"9f2c41d7a03b5e8812cc47f0b6a9d135","sequence":418,
 "uptime_ms":5231877,"link_epoch":2,"ble_connected":true,
 "plug_state":"connected","continuity":"unproven","reason":"status",
 "status":4,"status_uptime_ms":5227410,"power_kw":0,"usid":1,"s":1796118806,
 "lock_status":0,"lock_uptime_ms":5219030,"charger_status":4,
 "charger_status_uptime_ms":5219030,"protocol":"max_plus",
 "configured_current_a":10,"charger_l1_a":0,"charger_l2_a":0,"charger_l3_a":0,
 "power_boost_state":"enabled","power_boost_limit_a":16,
 "power_boost_uptime_ms":4410233,"managed":true,
 "controller":"3f9a0c1d2e4b5a69","adoption":"5d0e9b12","desired_seq":42,"charging_allowed":true,
 "current_limit_a":10,"lease_remaining_ms":51230,"desired_reason":"allowed",
 "execution":"start_unconfirmed","last_action":"start",
 "last_action_result":"acknowledged","last_action_uptime_ms":5228102}
```

Unknown is `null` (`"unknown"` for `plug_state`, `protocol` and
`power_boost_state`). A missing or malformed measurement is never reported as
zero. All times are gateway monotonic milliseconds since boot.

### Envelope

| Field | Type | Meaning |
|---|---|---|
| `version` | integer | `2`. Ignore unknown fields. |
| `boot_id` | string | Random 128-bit hexadecimal identifier of this gateway boot. |
| `sequence` | integer | Strictly increasing event number within the boot. |
| `uptime_ms` | integer | When the latest event was recorded. Not the sample time of any field. |
| `link_epoch` | integer | BLE connection count within the boot, **not** a vehicle connection identifier. |
| `ble_connected` | boolean | Gateway's observed BLE transport state. |
| `reason` | string | Latest event: `startup`, `ble_connected`, `ble_disconnected`, `mqtt_connected`, `invalid_status`, `status`, `lock_status`, `invalid_lock`, `desired`, `plug_state` or `power_boost`. Use the timestamps, not this, to judge freshness. |
| `continuity` | string | Always `unproven`. |

### Source samples

Each source has its own timestamp, taken when its reply was received. Judge
every group separately: a new envelope never makes an older sample fresh, and
the groups are never sampled together.

**`r_dat`, timestamp `status_uptime_ms`** (every status poll, default 10 s).
All fields in this group come from the same reply.

| Field | Type, unit | Meaning |
|---|---|---|
| `status_uptime_ms` | integer ms, null | Sample time of this group. |
| `status` | integer, null | Raw `r_dat.r.st`. |
| `power_kw` | number kW, null | Raw `r_dat.r.cp`; may be absent on legacy devices. |
| `usid` | integer, null | Raw `r_dat.r.usid`; connection identity semantics are unverified. |
| `s` | integer, null | Raw `r_dat.r.s`; 0 is preserved. On the tested charger it marks an established charging session, not physical connection or continuity. |
| `plug_state` | string | `connected`, `disconnected` or `unknown` from `status` and the model mapping. Not proof of physical connection or removal. |
| `protocol` | string | `max_plus`, `zentri` or `unknown`; best-effort mapping selection. |
| `configured_current_a` | integer A (0–255), null | `r_dat.r.cur`, the configured charging current limit. |
| `charger_l1_a`, `charger_l2_a`, `charger_l3_a` | number A, one decimal, null | Charger phase currents, `r_dat.r.L1`–`L3` (deci-amperes) divided by 10. The household/grid meter `r_dca` is never used. |

`configured_current_a` and each phase are validated individually (a
nonnegative integer; phases up to 65535 dA): a bad value is null without
discarding the sample. The phases are also null before the first status
sample; HA load balancing subtracts them from the grid current per phase. An unreadable reply, an error reply, or an invalid
`st`, `cp` or `usid` clears the whole group (`reason: invalid_status`).

**`r_sta`, own timestamps** (default 30 s).

| Field | Type | Meaning |
|---|---|---|
| `lock_status`, `lock_uptime_ms` | 0/1, integer ms, null | `r_sta.r.lock_status`: 1 locked, 0 unlocked; never inferred from `st`. |
| `charger_status`, `charger_status_uptime_ms` | integer, integer ms, null | Raw `r_sta.r.charger_status`. |

Each is validated independently; an invalid reply clears both. Lock reporting
is a charger-reported observation, not proof that a lock command completed.

**`r_hsh` (Power Boost), timestamp `power_boost_uptime_ms`.**

| Field | Type | Meaning |
|---|---|---|
| `power_boost_state` | `enabled`, `disabled`, `unknown` | Activation from the typed Power Boost implementation (see the README "Power Boost (DLM) control" section; verified on one setup only). |
| `power_boost_limit_a` | integer A, null | Configured limit; the same magnitude whether enabled or disabled. |
| `power_boost_uptime_ms` | integer ms, null | Time of that `r_hsh` read. |

**Power Boost is not polled.** It is read once after each BLE connection and
by typed `cmd/power_boost` requests, so its sample can be arbitrarily old. A
change made in the Wallbox app, by a raw `<base>/bapi` `w_hsh`, or by the
charger is not seen until the next read. A consumer that needs current
evidence publishes `cmd/power_boost` = `read` (no write) and requires a newer
`power_boost_uptime_ms`. A failed read, a write in progress, BLE loss or a
sample from an earlier link is `unknown`.

### Sample age

Age at the consumer is at least
`(uptime_ms - <sample>_uptime_ms) + (now - time of receipt)`. This omits the
delay between the event and delivery, which the gateway cannot bound.

### Desired state and execution

| Field | Meaning |
|---|---|
| `managed` | bool (persisted) |
| `controller` | current controller id, or null |
| `adoption` | gateway adoption epoch, 8 lowercase hex, always present; new at boot, on adoption and on a completed release. Messages must carry it |
| `desired_seq` | last accepted seq (0 when none) |
| `charging_allowed` | effective permission (managed, allow, lease valid) |
| `current_limit_a` | desired limit, null when not allowed |
| `lease_remaining_ms` | null when not allowed |
| `desired_reason` | `unmanaged`, `released`, `releasing` (release pending verification), `allowed`, `denied`, `lease_expired`, `no_controller` |
| `execution` | `idle`, `applying`, `current_unconfirmed` (no configured-current readback equal to the limit yet), `start_unconfirmed`, `stop_unconfirmed`, `cannot_stop_queued`, `ble_disconnected`, `status_stale`, `unmanaged` |
| `last_action` | `stop`, `start`, `resume`, `lock`, `unlock`, `current` or null |
| `last_action_result` | `acknowledged`, `unacknowledged` (written, outcome unknown), `not_sent` (nothing transmitted) or null |
| `last_action_uptime_ms` | when that action finished, or null |

The lease countdown alone does not publish; a desired or execution change does.
No field reports a physical outcome: verify from samples newer than
`last_action_uptime_ms`.

### Boot, reconnect and replay

Guaranteed:

- Within one `boot_id`, `sequence` increases with every distinct snapshot, and
  `uptime_ms` and sample timestamps never decrease.
- BLE loss clears every sample, Power Boost included. After reconnect
  `link_epoch` is higher and values are unknown until read on the new link.
- A new MQTT session first publishes `mqtt_connected` with `r_dat` and `r_sta`
  fields null until new samples.
- A cached Power Boost sample from the **same BLE link** survives an MQTT
  reconnect with its original `power_boost_uptime_ms`.

Not guaranteed; the consumer must handle these:

- **Cross-boot ordering.** `boot_id`s are random and `sequence` restarts.
  Reject retained messages, check receive-time freshness and treat a new
  `boot_id` as unknown.
- **Gateway restart.** Execution memory is RAM only; a START written before a
  reboot may still take effect. A managed gateway boots denied (controller
  none, new `adoption`) and stops/locks until HA's deny/allow; messages with the
  previous epoch are rejected.
- **Delayed delivery**, **missed transitions** (a replug between polls) and
  **silence** (a stalled gateway announces nothing; apply a receive-time limit).

### Plug mapping limits

`plug_state` is the single connection interpretation. It is unknown for
unsupported models, unreadable/invalid or stale (> 30 s) status, BLE loss,
and `r_dat` status 19 or 6 (except below). MAX/Plus status 0 is
reported as observed disconnected and
1, 2, 3, 4, 5, 8, 10, 11, 12, 13 and 18 as observed connected; Zentri 0 is
observed disconnected and 1–4 connected. Even these classifications are not
reliable enough to authorize a connection. Model changes, firmware differences,
sampling gaps, status debouncing, missing data, restart and delivery delay all
matter. A reboot, BLE interruption, failed poll, MQTT interruption or consumer
restart must invalidate any authorization whose continuity is uncertain.
New boot IDs, link epochs, `usid` or `s` values do not prove a new physical
session and cannot rule out an unseen new one.

For a MAX (`chg_project` family) reporting application firmware 6.14.7, the
gateway maps `st` 6 with a fresh (≤ 60 s) `r_sta` `charger_status` 19 to
connected and 6 to disconnected; anything else stays unknown. On the
specifically tested Pulsar MAX Pro with that firmware, the operator observed `lock_status=1` with `charger_status=19` when connected,
and `lock_status=1` with `charger_status=6` when disconnected. A consumer may
use those paired, fresh raw observations as model- and firmware-specific
physical connection observations; it must report unknown for missing, stale,
contradictory or unsupported observations. Do not extend this mapping to other
models or firmware. It does not establish a charging session or continuity.
The retained `car_connected` boolean alone must not be used to authorize unlock.
The gateway's `<base>/response/gateway` exposes `chg_project` and
`chg_app_fw` from `fw_v_`, but they are read at BLE initialization, have no
identity freshness timestamp, and can retain earlier values after a failed
read. The project identifies a family, not necessarily the Pro variant. They
alone cannot prove the model and current firmware for this mapping; consumers
need independently reliable identity and must fail closed when it is uncertain.

### Size

With every field at its widest the observation is 1071 bytes and a
`response/desired` reply 117 bytes (`tests/desired_state.py`, `sizes`).
PubSubClient needs 5 + 2 + topic + payload within its buffer, raised to 1280
bytes (`kMqttBufferBytes`), which leaves room for a 64-character `haDeviceId`.

### Compatibility

Version 2 removes `start_ready`, `start_blocked_reason`, `resume_state` and
`recovery_required`, the `readiness` reason, correlated `cmd/charging` JSON
commands (`{"action":..,"id":..}`) with their `response/charging` results, and
`cmd/recover_resume`. Plain commands are unchanged while unmanaged.

## Operator-supplied physical observations

The operator reported the following physical tests or prior experience on a
Pulsar MAX Pro with application firmware 6.14.7 on 2026-12-01; these were not
independently reproduced in this work and must not be generalized to other
firmware or chargers:

- STOP did not prevent autonomous charging after unplug/replug.
- Locking did not interrupt ongoing charging; locking prevented charging on
  the next physical connection. An established locked session permitted
  renewed vehicle energy demand after battery charging completed.
- Unlocking with a vehicle connected could automatically initiate charging;
  a paused session could be resumed with the charging switch.
- The operator supplied `r_dat` samples: paused original connection
  `st=4, s=1795971441, usid=1`; physically disconnected `st=0, s=0, usid=1`;
  reconnected and charging `st=1, s=1796118806, usid=1`. Further supervised
  testing found locked with vehicle connected `st=6, s=0, charger_status=19,
  lock_status=1`; locked with vehicle disconnected `charger_status=6,
  lock_status=1`. Locking prevented autonomous charging after disconnect,
  driving away and reconnecting. `s` reset on disconnect, remained zero on
  locked reconnection, and became positive when a new charging session was
  established; `usid` remained 1 across multiple physical connections. These
  observations do not establish `s` as a physical connection ID or prove
  continuity, and its behavior across all states remains unknown.

The operator explicitly accepts **lock persistence across reboot and
communication loss as an unverified assumption**, not a proven behavior. Lock
continuity through gateway, charger or network failures, lock behavior across
all pending/queued states, and physical energy enforcement remain unverified.
This firmware does not add lock control or treat that assumption as evidence.

The MQTT current command admits a valid current regardless of reported lock
state and queues the `w_mxI` BLE write, but is fire-and-forget: queue admission
and charger response are not published as confirmation. A fresh `r_dat.r.cur`
readback is mandatory to verify the requested limit before unlock; a missing
or mismatched readback must not be bypassed. Two supervised tests using the
existing production gateway and local MQTT integration physically verified
current adjustment while locked: with the vehicle disconnected the limit
changed from 10 A to 8 A, and with the vehicle connected it changed from 8 A
to 10 A. Each change was independently confirmed by a fresh `r_dat.cur`
observation. Both tests retained `st=6`, `s=0` and zero charging power. This
verifies those adjustments on the tested setup only; it does not change the
fire-and-forget command contract or establish charging safety, lock
enforcement, or behavior on other chargers and firmware.

`<base>/response/charging` and `response/desired` are non-retained and may be
lost. Zero power, an ACK, a skip or a missing response does not prove a queued
session was canceled.

## M3-F01 and enforcement blockers

While managed, a deny cancels any positive write not yet committed
(`not_sent`), but cannot recall a committed BLE operation. The existing fresh-state
guard permits a stop when `st` is 1 or 2 or power is at least 0.5 kW; it does
not establish safe cancellation in zero-power schedule, Power Boost, solar or
other queue states. Do not expand that predicate or retry toggles without
charger-specific evidence. `w_cha` has been observed to toggle in some states.
Queued states are therefore locked and reported as `cannot_stop_queued`
(see [desired-state-contract.md](desired-state-contract.md#limitations)).

The gateway's control owner is advisory. Native schedules, external manual
commands, vehicle demand or charger autonomy may start charging without this
controller. A live, proven plug identity and a verified charger-side inhibit
or independent enforcement mechanism are still required for guaranteed
connection-scoped physical authorization. Do not automatically unlock the
charger. Maintain explicit manual Wallbox fallback and Power Boost.

## Supervised physical commissioning — not yet performed

Do not flash, deploy or run these tests autonomously. A qualified operator must
be present at the charger, with a known manual emergency stop, safe access to
the Wallbox app and an independent power/current observation. Record charger
model and firmware, gateway revision, vehicle, timezone, Power Boost, native
schedules, Eco-Smart and lock settings. Disable competing automations only
after recording their settings; keep Power Boost and electrical protections
enabled. Capture timestamped raw `r_dat`, `r_sta`, `r_lse`, v1 observations,
command payloads and responses, physical cable state and measured power.
Each step starts from a verified stable state; stop immediately on unexpected
energization, command error, missing telemetry or unsafe current.

1. **Identity and locked ambiguity.** With no commands pending, sample
   unplugged and plugged states, then lock/unlock each manually and sample
   again. Record `st`, `charger_status`, `usid`, power and cable state, including
   both locked-with-car and locked-without-car, and raw `s`. Repeat plug cycles with the same
   and a second vehicle, including a replug within one poll interval. Expected:
   unknown is acceptable for ambiguous states; any changed or reused `usid`,
   missed edge or mixed status sample rules out treating it as a proven epoch.
2. **Autonomous and complete/re-demand.** Starting unplugged and disarmed,
   plug in without an external START and observe for at least two status polls
   and the configured charger delay. Repeat with a controlled native schedule
   window and, where available, solar/Power Boost queues. Reach Charge Complete,
   then request vehicle conditioning or other renewed demand without unplugging;
   separately unplug/replug after completion. Record all transitions and power.
   An unexpected start demonstrates lack of enforcement, not a passing test.
3. **Pending cancellation.** In separate controlled trials reach Waiting for
   Car, Waiting for Schedule, Power Boost queued and each physically available
   queue. Send one ordinary non-retained STOP, capture admission and preflight,
   exact `w_cha` write or skip, response and power; then observe through the
   queue approval or schedule window. Timeout after the tested window plus two
   status polls, or stop immediately on unexpected power. Do not send a second
   toggle to force a result. A skip, ACK, zero power or timeout without proving
   that delayed demand is canceled is **unconfirmed**, not success.
4. **Races and gaps.** With an approved instrumented test build, separately
   position STOP before dispatch, during fresh preflight, immediately after
   positive dispatch commitment and after a lost acknowledgment. Exercise BLE,
   MQTT and gateway interruptions separately, including unplug/replug while
   each is unavailable and a gateway reboot with pending intent. Verify no
   old queued positive is replayed, unknown is surfaced after reconnect, and
   ambiguity never restores authorization; observe independently for delayed
   charger actions. A gateway reboot loses the RAM guard and requires explicit
   operator reconciliation. MQTT QoS 0 means missing evidence fails the test.
5. **Command semantics.** Only with separate operator approval, test a single
   model-specific `w_cha` and `s_cmode {"mode":0}` in each attainable state,
   including 2, 3, 5, 6, 8, 10, 12, 18 and 19. Capture raw preflight and
   post-command responses and independently observe power and policy for the
   actual queue/window. Reject or ambiguity is not evidence that another state
   is safe. Confirm any candidate inhibit separately for autonomous replug,
   reboot, manual app access and restoration.

For every trial, the failure criterion is unexpected power, a missing/invalid
sample or acknowledgment, an uncontrolled competing controller, or a claim of
success without independent observation. On failure: stop the trial, use the
approved manual Wallbox or electrical isolation procedure, prevent further
automated STARTs, preserve logs, and restore the original schedule/lock/Eco
settings only after the operator confirms safety. For a delayed or ambiguous
gateway command, deny charging (`cmd/desired`) and observe; there is no latch
to bypass.

## Deployment, commissioning and rollback

This does not enable physical authorization; the HA consumer must remain fail
closed until the hardware blockers are resolved. Firmware and HA changes require
separate operator review and deployment; no automatic deployment is part of this
work. To roll back, first disable the consumer and use manual Wallbox operation,
then restore the previous gateway firmware using the operator's approved
procedure. Do not assume rollback or reboot cancels a charger-side pending
operation.

Observation and the desired-state executor are tested offline with simulated
charger replies only. Still to be commissioned on hardware, with supervision:

- `configured_current_a` and `charger_l1_a`-`l3_a` against the Wallbox app and
  an independent current measurement, idle and charging.
- After a STOP from the Wallbox app (the M3-F10 case) under allow: the executor
  writes one START on `st` 4 and none within 90 s unless charging is observed.
- `power_boost_state`/`limit_a` after BLE connect and after `cmd/power_boost`
  `read`.
- BLE loss, MQTT loss and gateway restart produce the unknown states above.
- `last_action_result` for an acknowledged, a skipped (`not_sent`) and an
  unacknowledged write.
- **`st` 6 after verified charging.** After a verified START, end the session
  while the charger is locked, with the vehicle connected and again after
  unplugging. Record raw `r_dat`, `r_sta` and `r_lse`, `plug_state` and
  `execution` until they stop changing. Expected: `st` 6 is treated as locked,
  never latches, and a later allow unlocks and starts on `st` 4.
