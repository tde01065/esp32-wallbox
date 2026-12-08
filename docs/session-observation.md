# M3 session observation and commissioning

Integration direction and responsibilities are in
[ADR 0001](adr/0001-energy-manager-integration.md).

This is diagnostic groundwork, not connection-scoped authorization or an
energy-access interlock. It does not change commands, Power Boost, native
schedules, or manual operation. A sampled plug indication cannot detect a
disconnect and reconnect between polls. The charger may energize autonomously
before an external controller can act.

## MQTT contract, version 1

This section is the authoritative gateway ↔ Home Assistant contract for
observation, START readiness and charging command results.

### Topic and delivery

`<base>/session_observation`, where `<base>` is `wallbox/<haDeviceId>`.
Non-retained JSON, QoS 0. The gateway publishes the newest snapshot after a
status or lock sample, a BLE link change, an invalidation, a readiness change
or a Power Boost change. Deliveries may be dropped or coalesced, `sequence`
values are skipped, and the subscriber may miss transitions. Neither
availability nor a retained `car_connected` message proves freshness.

### Representative payloads

Charger stopped and ready for another START:

```json
{"version":1,"boot_id":"9f2c41d7a03b5e8812cc47f0b6a9d135","sequence":418,
 "uptime_ms":5231877,"link_epoch":2,"ble_connected":true,
 "plug_state":"connected","continuity":"unproven","reason":"readiness",
 "status":4,"status_uptime_ms":5227410,"power_kw":0,"usid":1,"s":1796118806,
 "lock_status":0,"lock_uptime_ms":5219030,"charger_status":4,
 "charger_status_uptime_ms":5219030,"protocol":"max_plus",
 "configured_current_a":10,"charger_l1_a":0,"charger_l2_a":0,"charger_l3_a":0,
 "power_boost_state":"enabled","power_boost_limit_a":16,
 "power_boost_uptime_ms":4410233,"start_ready":true,"start_blocked_reason":null,
 "resume_state":"idle","recovery_required":false}
```

After a new BLE link, before any sample (the unknown representation):

```json
{"version":1,"boot_id":"9f2c41d7a03b5e8812cc47f0b6a9d135","sequence":502,
 "uptime_ms":6000120,"link_epoch":3,"ble_connected":true,
 "plug_state":"unknown","continuity":"unproven","reason":"ble_connected",
 "status":null,"status_uptime_ms":null,"power_kw":null,"usid":null,"s":null,
 "lock_status":null,"lock_uptime_ms":null,"charger_status":null,
 "charger_status_uptime_ms":null,"protocol":"unknown",
 "configured_current_a":null,"charger_l1_a":null,"charger_l2_a":null,
 "charger_l3_a":null,"power_boost_state":"unknown","power_boost_limit_a":null,
 "power_boost_uptime_ms":null,"start_ready":false,
 "start_blocked_reason":"status_unknown","resume_state":"idle",
 "recovery_required":false}
```

Unknown is `null` (`"unknown"` for `plug_state`, `protocol` and
`power_boost_state`). A missing or malformed measurement is never reported as
zero. All times are gateway monotonic milliseconds since boot, not wall-clock
time.

### Envelope

| Field | Type | Meaning |
|---|---|---|
| `version` | integer | `1`. Increments only if an existing field changes meaning; ignore unknown fields. |
| `boot_id` | string | Random 128-bit hexadecimal identifier of this gateway boot. |
| `sequence` | integer | Strictly increasing event number within the boot. |
| `uptime_ms` | integer | When the latest event was recorded. Not the sample time of any field and not the delivery time. |
| `link_epoch` | integer | BLE connection count within the boot, **not** a vehicle connection identifier. |
| `ble_connected` | boolean | Gateway's observed BLE transport state, not a guarantee of current radio connectivity. |
| `reason` | string | Latest event: `startup`, `ble_connected`, `ble_disconnected`, `mqtt_connected`, `invalid_status`, `status`, `lock_status`, `invalid_lock`, `readiness` or `power_boost`. Do not use it to decide which samples are new; use the timestamps. |
| `continuity` | string | Always `unproven`. No v1 value grants authorization. |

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
discarding the sample. An unreadable reply, an error reply, or an invalid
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

### START readiness

| Field | Type | Meaning |
|---|---|---|
| `start_ready` | boolean | The gateway currently knows of no reason a START (`start` or `resume`) would be refused or skipped. |
| `start_blocked_reason` | string, null | First applicable reason below; null exactly when ready. |
| `resume_state` | string | The resume/STOP interlock: `idle`, `pending`, `unresolved`, `failed`, `charging`, `stop-pending`, `stop-unresolved`, `stop-unsent`, `stopping`, `stop-failed`, `reconciling`, `policy-waiting`, `recovery-required`. Same names as `resume` on `response/charging`. |
| `recovery_required` | boolean | A committed START may still take effect; only operator `recover_resume` clears it. |

| `start_blocked_reason` (in precedence order) | Existing admission rule it reflects |
|---|---|
| `ble_disconnected` | A positive command is not queued without BLE. |
| `recovery_required` | The delayed-start latch blocks admission and dispatch. |
| `stop_pending` | A STOP is queued, executing, deferred (`stop-pending`, `stop-unresolved`) or retained unsent (`stop-unsent`). |
| `interlock` | The resume guard blocks START, including while it holds a confirmed `charging` outcome; see `resume_state`. |
| `recent_start` | A `w_cha` start was written less than 20 s ago; a second one would be skipped. |
| `status_unknown` | No valid `r_dat` since boot, BLE connect, MQTT connect or the last failed read. |
| `status_stale` | The `r_dat` sample is older than 30 s, or three status polls if longer. |
| `session_started` | The stop guard would not send a START on this sample (`st` 1 or 2, or ≥ 0.5 kW; original Pulsar: charging only). |

The first four are the predicate queue admission itself uses, and
`recent_start` and `session_started` reuse the dispatch checks. The two sample
rules are readiness evidence only: the BLE task still reads its own `r_dat`
before writing and refuses an unreadable one.

Under a manual/schedule override the gateway executes `start` and `resume` as
`s_cmode {"mode":0}` instead of `w_cha`. With a locked (`st` 6) or paused
(`st` 4) zero-power sample and an idle guard, `start_ready` is true and that
command is admitted. Readiness is deliberately more conservative than this
path in two cases:

| Case | What execution would do | Consequence of following readiness |
|---|---|---|
| `recent_start` | The 20 s window applies to `w_cha` only; `s_cmode` would be written. | A START waits at most for the rest of the window. |
| `session_started` with `st` 2 and less than 0.5 kW | Writes `s_cmode` and relies on its reply. `s_cmode` was measured as rejected in `st` 2, which leaves the guard `failed` until charging is observed or `recover_resume`. | `start_ready` stays false for as long as `st` 2 lasts, with no timeout. A STOP is the ordinary way out; readiness returns after settled samples. |

**A physical STOP is visible before START is ready.** After a verified START
stopped externally, `power_kw` and the phases show zero on the first sample,
while `start_ready` stays false until the guard has two settled samples and,
for a resume that confirmed its policy, the following override reading from
`r_lse` (about every 30 s). Wait for `start_ready`; do not treat zero power as
readiness. A failed, unreadable or suppressed status poll, or a BLE disconnect,
discards the settled samples collected so far, so two new ones are needed. Only
`st` 4 or 0 with `cp` 0 settles: a verified session that ends in any other
state, `st` 6 included, stays blocked (readiness and execution alike; see the
`st` 6 commissioning scenario below).

Readiness is advisory. The gateway enforces its checks again at admission and
dispatch. `start_ready` does not cover a full queue (`busy`), the 15 s expiry
of a queued START, a START already queued but not yet executed, plug, lock,
schedule or vehicle conditions, or `control_owner`.

**Unlock and current changes have different rules and no readiness flag.**
The gateway applies no interlock to `cmd/lock` or `cmd/current`: they need
only a BLE connection (`ble_connected`) and queue space, and are **not**
blocked by a pending STOP, the resume guard or recovery. A current value
outside 6 A to the charger ceiling is dropped. Both are fire-and-forget with
no result. The consumer must apply its own conditions (unlocking with a vehicle
connected may start charging) and verify with a later `configured_current_a`
(`status_uptime_ms`) or `lock_status` (`lock_uptime_ms`). `start_ready` never
applies to STOP, which should always be sent when wanted.

### Charging command results

`<base>/cmd/charging` accepts the unchanged plain payloads and also:

```json
{"action":"start","id":"ha-7f3c9a"}
```

`action` is `start`, `stop` or `resume`. `id` is optional, 1–36 characters of
`A-Z a-z 0-9 . _ -`. An unusable `id` rejects START and resume; a STOP still
runs, without correlated results. Without a usable `id` the existing replies
are published. **Firmware without this feature ignores the JSON form, STOP
included**: use it only while the current boot's observations contain
`start_ready`. Plain `stop` always works.

Results for a command with an `id` are published non-retained on
`<base>/response/charging`, replacing the legacy queue replies for that
command. The topic is shared:

- Guard-state messages and the replies to plain commands carry neither
  `command_id` nor `result`. They are never a result, for any command.
- A consumer takes a message as its result only if `command_id` equals the id
  it sent. The latest message on the topic may belong to anything else; a
  guard-state message commonly follows a result.
- A `rejected` result for an unusable `id` has `command_id: null` and matches
  no command.
- `accepted` is the only non-final result. `rejected` and a planner skip
  (`not_dispatched`) arrive without it, and it may be lost. It must never
  replace another result for the same id; do not order results by `uptime_ms`.
- Use a new `id` for every command. The gateway does not deduplicate them.

```json
{"command_id":"ha-7f3c9a","result":"accepted","reason":null,
 "resume_state":"idle","boot_id":"9f2c41d7a03b5e8812cc47f0b6a9d135",
 "link_epoch":2,"uptime_ms":5232004}
```

```json
{"command_id":"ha-7f3c9a","result":"dispatched","reason":null,
 "resume_state":"pending","boot_id":"9f2c41d7a03b5e8812cc47f0b6a9d135",
 "link_epoch":2,"uptime_ms":5233590}
```

| `result` | Meaning | `reason` |
|---|---|---|
| `accepted` | Queued only: nothing written, no charger reply. Execution can still refuse it. | null |
| `rejected` | Not queued. | `invalid_payload`, `unknown_action`, `invalid_id`, `ble_disconnected`, `busy` |
| `not_dispatched` | Known not to have reached dispatch commitment: nothing was written for this command. | `already-in-target-state`, `not-paused`, `interlocked-at-admission`, `cancelled-by-stop-or-reconciliation`, `already-started`, `not-charging`, `interlock` (see `resume_state`), `not_sent` (expired, disconnected or unreadable preflight) |
| `dispatched` | Dispatch was committed and the charger returned an accepting reply to it. | null |
| `failed` | Dispatch was committed and no accepting reply followed. Whether it took effect is unknown. | `unacknowledged` |

**Commitment is not transmission.** It is the last point at which STOP,
expiry or disconnect can cancel a write, and it precedes the BLE write call.
`failed` therefore covers a write that failed or was only partly sent, a lost or
late reply and an explicit charger rejection; the gateway does not distinguish
them. A resume whose fresh status read fails writes nothing but latches the
guard: it reports `not_dispatched` / `interlock` with `resume_state: failed`.

**No result reports a physical outcome**; there is no `verified` result.
Verify with an observation that has the result's `boot_id` and `link_epoch`
and `status_uptime_ms` greater than the `uptime_ms` of the `dispatched` or
`failed` result.

A STOP reported `not_dispatched` with `reason: interlock` may have its intent
retained (`stop-pending`, `stop-unsent`); a later deferred write produces no
further correlated result, so follow `resume_state` and the samples. A second
STOP while one is queued is `rejected`/`busy`; the first is retained.

Results are best effort: QoS 0, a four-entry queue, dropped while MQTT is down,
and a command may end with `accepted` as its only delivered result. The gateway
does not deduplicate `id`s. A missing result is unknown, not failure.

### Home Assistant migration (recommended)

1. **START:** send the correlated JSON form only after a fresh, non-retained
   observation of the current `boot_id` contains `start_ready`. That
   establishes support; send when `start_ready` is true.
2. **STOP:** always send plain `stop`, whatever the gateway firmware. Older
   firmware ignores the JSON form, and a rollback can happen unnoticed.
3. **Outcome:** verify every physical effect from observations. A result,
   `dispatched` included, is not proof, and a missing result is unknown. Plain
   `stop` has no correlated result.
4. **Lock and current:** keep the existing plain `cmd/lock` and `cmd/current`
   commands and verify them from `lock_status` and `configured_current_a`.

### Boot, reconnect and replay

Guaranteed:

- Within one `boot_id`, `sequence` increases with every distinct snapshot, and
  `uptime_ms` and sample timestamps never decrease.
- BLE loss clears every sample, Power Boost included, and sets `start_ready`
  false. After reconnect `link_epoch` is higher and values are unknown until
  read on the new link; readiness never rests on an earlier link.
- A new MQTT session first publishes `mqtt_connected` with `r_dat` and `r_sta`
  fields null and `start_ready` false until a new `r_dat`.
- A cached Power Boost sample from the **same BLE link** survives an MQTT
  reconnect with its original `power_boost_uptime_ms`, since nothing would
  poll it again. Republishing never changes a sample timestamp.

Not guaranteed; the consumer must handle these:

- **Cross-boot ordering.** `boot_id`s are random and unordered, and `sequence`
  restarts. Comparing IDs cannot reject a late message from an earlier boot.
  Reject retained messages, check receive-time freshness, treat any new
  `boot_id` as unknown and suspend, and do not return to an abandoned one.
  This narrows replay; it does not solve it.
- **Gateway restart.** The resume guard and recovery latch are RAM only. After
  a reboot `start_ready` can become true although a START committed before the
  reboot may still take effect.
- **Delayed delivery** of a QoS 0 message makes the computed sample age too
  low.
- **Missed transitions**, including a BLE drop and reconnect between
  deliveries (visible only as a changed `link_epoch`) or a replug between
  polls.
- **Silence.** If the gateway stalls, nothing announces `status_stale`; apply a
  receive-time limit.

### Plug mapping limits

The gateway's `plug_state` remains unknown for unsupported models,
unreadable/invalid status, and `r_dat` status 6 or 19. MAX/Plus status 0 is
reported as observed disconnected and
1, 2, 3, 4, 5, 8, 10, 11, 12, 13 and 18 as observed connected; Zentri 0 is
observed disconnected and 1–4 connected. Even these classifications are not
reliable enough to authorize a connection. Model changes, firmware differences,
sampling gaps, status debouncing, missing data, restart and delivery delay all
matter. A reboot, BLE interruption, failed poll, MQTT interruption or consumer
restart must invalidate any authorization whose continuity is uncertain.
New boot IDs, link epochs, `usid` or `s` values do not prove a new physical
session and cannot rule out an unseen new one.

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

### Size

With every field at its widest the observation is 848 bytes and a command
result 263 bytes (measured by `tests/session_readiness.py`). PubSubClient needs
5 + 2 + topic + payload within the unchanged 1024-byte buffer, which leaves 169
bytes of topic (a `haDeviceId` of up to 141 characters).

### Compatibility

All additions are additive: existing fields, topics and plain command payloads
keep their meaning. Consumers see two new `reason` values and extra envelopes
(readiness and Power Boost changes) that repeat unchanged sample timestamps.
`status_uptime_ms` is now stamped on receipt of the reply, which can be
slightly earlier than before when the same poll also executes a deferred STOP.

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

`<base>/response/charging` is non-retained and may be lost; only commands sent
with an `id` are correlated (see "Charging command results"). In its guard-state
messages, `requested`/`stop-pending` means intent retained, `submitted`/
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

## Commissioning status, 8 December 2026: incomplete

Same charger, firmware and gateway revision as the 7 December entry below, Power
Boost enabled. Operator-reported results, checked against controller history.
**Supersedes** that entry's statements that no energy was delivered at 6 A and
that ramp, STOP and same-session resume were not exercised.

Demonstrated: automatic unlock at 6 A and a new session; physical charging at
6 A; paced 1 A increases to 10 A; STOP of active charging; resume of the same
session with a reduction to 6 A before START; locking; readiness restored.

Original test results stand: in the first run the test required power before the
first increase and timed out. In the second, charging was stable with 10 A
configured but drew only a little over 7 A, so the criterion of at least 9 A
timed out.

Review decisions: drawing below the configured limit is normal here (mechanism
unknown, see
[CHARGER_QUIRKS §8](CHARGER_QUIRKS.md#8-charging-current-what-is-observable));
raising the current on `st` 1 before measured power is accepted; the stability
criterion is 60 s of uninterrupted charging with the paced ramp allowed, and
drawn current need not reach the limit.

Still open: deliberate disconnect and reconnect, scheduled charging, the failure
and interruption cases, and the procedures and checks listed below that these
runs did not cover. None of the numbered procedures below has been dropped.

## Commissioning status, 7 December 2026: suspended, incomplete

Pulsar MAX Pro, application firmware 6.14.7, gateway revision
`eacd0b99ad1b45b1defc25b55dbe4a92ae30431c` (`v3.2.23-57-geacd0b9`), controlled
by Home Assistant with Power Boost enabled. Operator-reported results; the
charging procedures below have not been completed.

**Recovery, verified in production.** The guard was `stop-unresolved` with
`recovery_required=true` on a locked charger (`st` 6). After the controller was
disarmed, the vehicle disconnected and the charger unlocked, `st` 0,
`charger_status` 0, `lock_status` 0, `s` 0 and zero power were observed twice.
One `cmd/recover_resume` `confirmed` moved the guard through `reconciling` to
`idle` with `recovery_required=false` and `start_ready=true`, seen on two
observations. Same `boot_id` and `link_epoch`; no reboot, OTA or firmware
change. Procedure: README "Deliberate recovery".

How that latch arose: a resume of a paused, locked session was acknowledged,
the session was then lost (`st` 6, `s` 0) before charging was observed, and the
controller's STOP latched delayed-START recovery; `stop-pending` became
`stop-unresolved` after 120 s. This is the intended behaviour.

**New session, partial.** An UNLOCK at 6 A configured established a session
(`st` 2) that delivered no power. It was reported ended (`st` 0) after about
40 s; the controller then locked the charger and the guard stayed `idle` with
`start_ready=true`. No START, STOP or current command was sent.

**Connection reporting.** Afterwards `charger_status` stayed 6 (locked, no
vehicle) although the vehicle had been physically reconnected earlier, across
13 observations in 90 s. Why the session and vehicle detection were lost is
unresolved. No gateway defect has been established.

**Not achieved:** energy delivery. **Not exercised:** current ramp, stable
charging, STOP of active charging, same-session resume.

Open observations, not verified defects:

- Repeated attempts at 6 A configured delivered no energy. An earlier manual
  charge at 7 A did. Any significance of 6 versus 7 A is an unverified
  hypothesis, confounded by the intermittent vehicle detection.
- `st` 1 was reported earlier before any measured energy delivery; open for
  acceptance review.

## Supervised physical commissioning — not completed

**Scope proposal, 8 December 2026**, proportionate to ADR 0001. The procedures
below are kept as written for reference; where they differ, this table applies.
Nothing unexecuted counts as passed.

| Procedure | Proposed scope |
|---|---|
| 1. Identity and locked ambiguity | keep supported connection observations and deliberate disconnect/reconnect. Removed: unique vehicle identity, a second vehicle, sub-poll replug detection |
| 2. Autonomous and complete/re-demand | keep Full charge standby, renewed demand and manual fallback. Removed: exhaustive native schedule, solar queue and autonomous charging trials |
| 3. Pending cancellation | keep one representative supervised cancellation; other queue states by offline coverage. A skip, ACK or zero power is not confirmed cancellation, and no universal physical cancellation is claimed |
| 4. Races and gaps | offline regression and fault injection; no instrumented production firmware; physical interruptions together with the watchdog work |
| 5. Command semantics | removed from mandatory commissioning; verify the supported command contract. Unknown protocol semantics remain limitations |

Of the hardware checks under "Deployment, commissioning and rollback" below:
app STOP, `st` 6 after charging and an accepted START belong to the session
lifecycle tests; skipped and rejected results rest on offline tests; the
interruption checks move to the watchdog work.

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

## Deployment, commissioning and rollback

This does not enable physical authorization; the HA consumer must remain fail
closed until the hardware blockers are resolved. Firmware and HA changes require
separate operator review and deployment; no automatic deployment is part of this
work. To roll back, first disable the consumer and use manual Wallbox operation,
then restore the previous gateway firmware using the operator's approved
procedure. Do not assume rollback or reboot cancels a charger-side pending
operation.

Observation, readiness and command results are tested offline with simulated
charger replies only. Still to be commissioned on hardware, with supervision:

- `configured_current_a` and `charger_l1_a`-`l3_a` against the Wallbox app and
  an independent current measurement, idle and charging.
- After a STOP from the Wallbox app (the M3-F10 case): zero power appears before
  `start_ready`, and a START sent once ready is accepted and physically starts.
- `power_boost_state`/`limit_a` after BLE connect and after `cmd/power_boost`
  `read`.
- BLE loss, MQTT loss and gateway restart produce the unknown states above.
- Command results for an accepted, a skipped and a rejected START.
- **`st` 6 after verified charging.** After a verified START, end the session
  while the charger is locked, with the vehicle connected and again after
  unplugging. Record raw `r_dat`, `r_sta` and `r_lse`, `resume_state` and
  `start_ready` until they stop changing, and whether `st` 4 or 0 ever appears.
  The current guard settles only on those two: while `st` stays 6 it remains
  `charging` with START blocked. Report the result before any change; no new
  meaning is assigned to `st` 6 without that evidence.
