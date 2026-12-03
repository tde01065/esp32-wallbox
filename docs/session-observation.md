# M3 session observation and commissioning

Integration direction, responsibilities and the planned additive extension of
this contract are in [ADR 0001](adr/0001-energy-manager-integration.md).

This is diagnostic groundwork, not connection-scoped authorization or an
energy-access interlock. It does not change commands, Power Boost, native
schedules, or manual operation. A sampled plug indication cannot detect a
disconnect and reconnect between polls. The charger may energize autonomously
before an external controller can act.

## MQTT contract, version 1

The gateway publishes non-retained JSON to
`wallbox/<haDeviceId>/session_observation` after each status observation or
invalidation. MQTT is QoS 0; deliveries may be dropped or coalesced, and the
subscriber may miss transitions. A new MQTT session starts with an unknown
observation; a later status poll is required to report a plug indication.
Neither availability nor a retained `car_connected` message proves freshness.

| Field | Meaning |
|---|---|
| `version` | Integer `1`. |
| `boot_id` | Random 128-bit hexadecimal identifier generated for this gateway boot. |
| `sequence` | Increasing observation/invalidation number within the boot; skipped numbers are possible. |
| `uptime_ms` | Gateway monotonic milliseconds when the latest event was recorded, not wall-clock time or time of delivery. It is not necessarily the sample time of every field. |
| `link_epoch` | BLE connection count within the boot, **not** a vehicle connection identifier. |
| `ble_connected` | Gateway's observed BLE transport state, not a guarantee of current radio connectivity. |
| `plug_state` | `connected`, `disconnected`, or `unknown`, based only on the latest sampled status and selected model mapping. These are observations, not proof of physical connection or removal. |
| `continuity` | Always `unproven`. No v1 value grants authorization. |
| `reason` | `startup`, `ble_connected`, `ble_disconnected`, `mqtt_connected`, `invalid_status`, `status`, `lock_status`, or `invalid_lock`. `invalid_lock` may accompany a valid `charger_status`. |
| `status` | Raw `r_dat.r.st`, or null. |
| `status_uptime_ms` | Monotonic time of the `r_dat` sample used for `status`, `power_kw`, `usid`, `s` and `plug_state`, or null. |
| `power_kw` | Raw `r_dat.r.cp`, or null if absent. This is not a commanded-current value and may be absent on legacy devices. |
| `usid` | Raw nonnegative `r_dat.r.usid`, or null if absent. Its connection identity semantics are unverified. |
| `s` | Raw nonnegative integer `r_dat.r.s`, or null when absent or invalid; 0 is preserved. On the tested charger it marks an established charging session, not physical connection or proven continuity. |
| `lock_status` | Independently sampled `r_sta.r.lock_status`: 1 locked, 0 unlocked, or null unknown/unavailable; never inferred from `st`. |
| `lock_uptime_ms` | Monotonic time of the valid `r_sta` lock sample, or null when lock state is unknown. |
| `charger_status` | Raw nonnegative integer `r_sta.r.charger_status`, or null when absent or invalid. |
| `charger_status_uptime_ms` | Monotonic time of the valid `r_sta` charger-status sample, or null when unavailable. |
| `protocol` | `max_plus`, `zentri`, or `unknown`; mapping selection is best effort, not a compatibility guarantee. |

`r_dat` and `r_sta` are sampled separately, normally every 10 and 30 seconds,
respectively, subject to configuration and BLE activity. An `r_dat` event does
not refresh `r_sta` fields or vice versa. Each `r_sta` field is validated
independently: a missing or invalid field clears that field and its timestamp;
an invalid response clears both. An invalid `r_dat` sample or BLE or MQTT
invalidation clears all samples. Consumers must assess the freshness of each
sample independently, including elapsed time since receipt; a new observation
event does not make an older field fresh. Lock reporting is a charger-reported
observation, not an independent electrical measurement or proof that a lock
command has completed.

The gateway's `plug_state` remains unknown for unsupported models,
unreadable/invalid status, and `r_dat` status 6 or 19. MAX/Plus status 0 is
reported as observed disconnected and
1, 2, 3, 4, 5, 8, 10, 11, 12, 13 and 18 as observed connected; Zentri 0 is
observed disconnected and 1–4 connected. Even these classifications are not
reliable enough to authorize a connection. Model changes, firmware differences,
sampling gaps, status debouncing, missing data, restart and delivery delay all
matter. A reboot, BLE interruption, failed poll, MQTT interruption or consumer
restart must invalidate any authorization whose continuity is uncertain.
Even without such an interruption, a quick replug can occur between samples.
Consumers must reject stale, retained, duplicate and out-of-order data, check
the boot ID, sequence and their own receive-time freshness, and fail closed.
New boot IDs, link epochs, `usid` or `s` values do not prove a new physical session
and cannot rule out an unseen new one.

For the specifically tested Pulsar MAX Pro with application firmware 6.14.7,
the operator observed `lock_status=1` with `charger_status=19` when connected,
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

The existing `<base>/response/charging` is non-retained, uncorrelated and may
be lost. `requested`/`stop-pending` means intent retained, `submitted`/
`stopping` means submission, not physical completion; `observed-stopped` means
settled samples, not proof a delayed start cannot still execute. Unresolved,
failed and recovery-required states require intervention. Zero power, an ACK,
a skip or a missing response does not prove a queued session was canceled.

## M3-F01 and enforcement blockers

An admitted STOP cancels older queued positive commands even before current
flows, but cannot recall a committed BLE operation. The existing fresh-state
guard permits a stop when `st` is 1 or 2 or power is at least 0.5 kW; it does
not establish safe cancellation in zero-power schedule, Power Boost, solar or
other queue states. Do not expand that predicate or retry toggles without
charger-specific evidence. `w_cha` has been observed to toggle in some states.
The resume/STOP recovery latch is RAM-only and is lost on gateway reboot.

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
gateway command follow the deliberate recovery procedure in the README; never
reboot merely to bypass the latch.

## Compatibility, deployment and rollback

Existing MQTT topics and commands are unchanged. This additive contract can be
deployed before a compatible consumer, but it does not enable physical
authorization; the HA consumer must remain fail closed until the hardware
blockers are resolved. Firmware and HA changes require separate operator
review and deployment; no automatic deployment is part of this work. To roll
back, first disable the consumer and use manual Wallbox operation, then restore
the previous gateway firmware using the operator's approved procedure. Do not
assume rollback or reboot cancels a charger-side pending operation.
