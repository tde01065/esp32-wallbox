# Desired-state contract, version 2

The gateway is a protocol adapter. Home Assistant (Energy Manager EV) owns all
charging policy, economics and load balancing and publishes a *desired state*.
The gateway translates it to BLE, serializes writes, keeps the Wallbox
sequencing (current → unlock → start), protects against unsafe toggle
repetition and reports execution uncertainty. It holds no charging policy.

Code: `include/wb_desired.h`, `src/wb_desired.cpp` (pure contract and executor
decision, host-tested), glue in `src/wb_charge_control.cpp`. Tests:
`tests/desired_state.py`; cross-component vectors: `tests/contract_v2_vectors.json`.

## HA → gateway: `<base>/cmd/desired`

Non-retained (retained deliveries are rejected like every `cmd/` topic). JSON
object; unknown keys are ignored.

```json
{"v":2,"controller":"3f9a0c1d2e4b5a69","seq":42,"managed":true,
 "charging_allowed":true,"current_limit_a":8,"lease_s":60}
```

| Field | Rule |
|---|---|
| `v` | 2 |
| `controller` | 8–32 chars `[0-9a-f]`, random per HA controller start |
| `seq` | integer 1..2^31-1, strictly increasing per controller |
| `managed` | bool; `false` = release |
| `charging_allowed` | bool, required when managed |
| `current_limit_a` | integer 6..32 and ≤ charger ceiling, required when allowed |
| `lease_s` | integer 10..120, required when allowed; counted from receipt on the gateway monotonic clock |

Kinds: **deny** (managed, not allowed), **allow** (managed, allowed),
**release** (`managed:false`).

Acceptance, in order:

1. Malformed or invalid → `rejected`/`invalid`.
2. deny: accepted from a different controller (adopts it and its seq) or from
   the current controller with a higher seq; otherwise `ignored`/`stale`.
   Sets managed = true.
3. allow: accepted only from the current controller with a higher seq
   (otherwise `rejected`/`controller_mismatch` or `ignored`/`stale`). Lease
   expiry = receipt + `lease_s`.
4. release: as allow; sets managed = false.

Effective permission = managed ∧ last accepted kind is allow ∧ lease not
expired. Lease expiry is a deny (`desired_reason: lease_expired`) until a newer
allow. No cross-controller message can restore permission.

Only `managed` is persisted (NVS key `ev_managed`, written on change). At boot
the controller is none, seq 0 and permission denied: a persisted managed
gateway enforces deny from boot. Firmware before v2 / fresh install: unmanaged.

Every message gets a best-effort, non-retained reply on `<base>/response/desired`:

```json
{"result":"accepted","reason":null,"controller":"3f9a0c1d2e4b5a69","seq":42}
```

`result` is `accepted`, `ignored` or `rejected`; `reason` null, `invalid`,
`stale` or `controller_mismatch`. `controller`/`seq` echo the message, or are
null when it could not be parsed.

## Gateway → HA: `session_observation` version 2

See [session-observation.md](session-observation.md). Added fields: `managed`,
`controller`, `desired_seq`, `charging_allowed`, `current_limit_a`,
`lease_remaining_ms`, `desired_reason`, `execution`, `last_action`,
`last_action_result`, `last_action_uptime_ms`. Removed: `start_ready`,
`start_blocked_reason`, `resume_state`, `recovery_required`.

HA load balancing uses the charger phase currents `charger_l1_a`,
`charger_l2_a`, `charger_l3_a`: amperes (number, one decimal) = `r_dat.r.L1`–`L3`
(deci-amperes) / 10, from the same `r_dat` sample as `status` and
`status_uptime_ms`. Each is null when that sample has no valid nonnegative
integer value (≤ 65535 dA), before the first status sample, and after an
invalid status, BLE loss or MQTT reconnect.

## Executor (managed only)

Level-triggered on the BLE task: after every status poll (`r_dat`, ≤ 10 s) and
immediately after a desired change, lease expiry or an acknowledged
current/lock write. At most one write per cycle.

started = `st` 1 or 2, or ≥ 0.5 kW (`wb_stop_guard::sessionStarted`).
locked = `lock_status` 1, or a fresh `st` 6.

**Deny**

1. Fresh sample started → STOP. A second STOP only after 15 s **and** a fresh
   post-write sample still started (the toggle then pauses). Otherwise LOCK
   if unlocked, else `stop_unconfirmed`.
2. Not locked → LOCK (`w_lck 1`), then `r_sta` is re-read. Repeated at most
   every 30 s. Written even on a stale status (locking never starts charging).
3. Locked: `status_stale`, `stop_unconfirmed`, `cannot_stop_queued`
   (`st` 3, 8, 10, 18) or `idle`.

**Allow** (needs BLE, `r_dat` ≤ 30 s old and no unresolved STOP)

1. `configured_current_a` ≠ limit → `w_mxI` (reductions included). Retry ≥ 15 s.
2. Locked → UNLOCK (`w_lck 0`), then `r_sta` re-read. Retry ≥ 30 s.
3. `st` 4 and not started → START (`w_cha` start, or `s_cmode {"mode":0}`
   under a manual/schedule override). No second START/resume within 90 s
   unless charging is observed (`start_unconfirmed`).
4. Otherwise `idle` (including `st` 3/10/18 under allow).

Every toggle reads a fresh `r_dat` first and is not sent unless it still
qualifies (STOP: started; START: `st` 4). Every positive write re-checks the
**current** effective permission under the admission mutex at the dispatch
commitment; a deny or changed limit in between cancels it (`not_sent`).
Negative writes (STOP, LOCK) are never cancelled.

`last_action_result`: `not_sent` (nothing transmitted), `unacknowledged`
(written, no accepting reply; outcome unknown), `acknowledged`.

## Single actuation path

While managed, every legacy charge entry point is refused with
`{"error":"managed",...}` (HTTP 409; MQTT best effort on `response/charging`,
`response/lock`, `response/current` or `response/<met>`; always logged):
MQTT `cmd/charging`, `cmd/lock`, `cmd/current`, `cmd/resume_schedule`, raw
`<base>/bapi` and HTTP `/api/command` actions or raw BAPI writes of `w_cha`,
`w_lck`, `w_mxI`, `s_cmode`; requests already queued are refused at the
drain. Unmanaged, they run as one-shot commands through the fresh-state stop
guard. `cmd/recover_resume` no longer exists. `cmd/power_boost` is unaffected.

## Deviations from the draft (contract-v2)

- An allow from the current controller with a higher seq is also accepted when
  the gateway is unmanaged after a release, and sets managed = true again.
- `response/desired` echoes null `controller`/`seq` for an unparseable payload.
- Queued statuses are 3, 8, 10 and 18; under allow they are `idle`.
- `st` 6 counts as locked for decisions; its `plug_state` mapping applies only
  to MAX app firmware 6.14.7 with `charger_status` ≤ 60 s old.
- The Power Boost "STOP pending" preemption was removed with the priority
  STOP; Power Boost requests and the executor share the BLE task in order.
- The MQTT buffer was raised from 1024 to 1280 bytes (+256 B heap): the
  worst-case v2 observation is 1071 bytes.

## Limitations

- **BLE down:** the gateway cannot stop. `execution: ble_disconnected`; Power
  Boost and the electrical protection remain the protection.
- **Queued `st` 3/10 (and 8/18):** no toggle is safe (it would start), so the
  charger is locked and a STOP is written on the first started sample, within
  one poll (≈ 10 s) plus the fresh pre-read.
- **Gateway crash/reboot:** execution memory (pending STOP/START) is RAM only.
  A persisted managed gateway boots into deny and stops/locks again.
- **HA loss:** a stop follows the lease expiry (≤ 120 s, HA uses 60 s) plus up
  to one poll interval.
- A STOP that was written but not confirmed is reported, not repeated blindly.
- Managed mode is verified only for Pulsar MAX/Plus command semantics.
- Unlocking with a car connected may start charging autonomously.
