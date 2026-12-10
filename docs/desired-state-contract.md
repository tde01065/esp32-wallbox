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
{"v":2,"controller":"3f9a0c1d2e4b5a69","seq":42,"adoption":"7c01e3aa",
 "managed":true,"charging_allowed":true,"current_limit_a":8,"lease_s":60}
```

| Field | Rule |
|---|---|
| `v` | 2 |
| `controller` | 8–32 chars `[0-9a-f]`, random per HA controller start |
| `seq` | integer 1..2^31-1, strictly increasing per controller |
| `adoption` | the gateway's current adoption epoch, 8 chars `[0-9a-f]`, copied from `session_observation.adoption`; required for every effect except a deny's revocation |
| `managed` | bool; `false` = release |
| `charging_allowed` | bool, required when managed |
| `current_limit_a` | integer 6..32 and ≤ charger ceiling, required when allowed |
| `lease_s` | integer 10..120, required when allowed; counted from receipt on the gateway monotonic clock |

Kinds: **deny** (managed, not allowed), **allow** (managed, allowed),
**release** (`managed:false`).

**Adoption epoch.** The gateway publishes `adoption` (8 lowercase hex, from
the hardware RNG) in every observation and response. It draws a new one at
boot, on every adoption, when a release completes and when an allow lease
expires. It is never persisted.

Acceptance, in order:

0. An expired allow lease ends the adoption first (controller cleared, seq 0,
   new epoch). The gateway tick does this within one loop of the expiry; a
   message arriving before the tick triggers it itself, so it is evaluated
   against the ended adoption.
1. Malformed or invalid → `rejected`/`invalid` (no effect).
2. **deny always revokes** the current permission first, whatever its
   controller, epoch or seq (a negative is always safe). Then:
   - wrong or missing `adoption` → `ignored`/`adoption_mismatch` (revocation
     only; on an unmanaged gateway it is a no-op and never re-manages);
   - controller ≠ adopted (or none) → **adopt**: controller and seq baseline
     from the message, managed = true, new epoch, `accepted`;
   - adopted controller, seq > last → `accepted` (seq updated);
   - otherwise `ignored`/`stale`.
3. allow and release: accepted only if controller = adopted
   (else `rejected`/`controller_mismatch`), `adoption` = current epoch (else
   `rejected`/`adoption_mismatch`) and seq > last (else `ignored`/`stale`).
   Allow: lease expiry = receipt + `lease_s`.
4. An accepted deny or allow cancels a pending release.

Effective permission = managed ∧ not releasing ∧ last accepted kind is allow ∧
lease not expired. Lease expiry is a deny (`desired_reason: lease_expired`)
that also ends the adoption: no allow, however new, restores it; the
controller must adopt again.

Guarantees (no MQTT ordering assumption; QoS 1 may redeliver or delay):

- A retired controller (another controller adopted since) cannot regain
  positive authority: its allow is a `controller_mismatch`, and it can only
  re-adopt with a deny carrying the epoch published *after* the takeover.
- A reboot invalidates every earlier (controller, epoch) pair; retained or
  replayed messages are rejected by the epoch.
- A completed release cannot be undone by old messages (controller cleared,
  new epoch).
- Each allow is single-use (strict seq). After HA loss, permission ends at
  most one lease after receipt of the last accepted allow, including one
  delivered late. An expired lease cannot be resurrected: any allow carrying
  the expired epoch is rejected (`controller_mismatch`).

Takeover / HA restart / expired lease: HA reads `adoption` from the
observation, sends a deny with it (adopted; the epoch is renewed), then an allow
with the new epoch from the response or the next observation, subject to its
normal electrical validation. No manual re-arm.

**Release.** An accepted release makes permission deny and puts the gateway in
`releasing` (`desired_reason: releasing`, still managed); the executor keeps
executing the deny (STOP, LOCK). The release completes (`managed = false`
persisted, controller cleared, seq 0, new epoch, `desired_reason: released`)
only when the deny decision is `idle`: BLE up, status ≤ 30 s old, not started,
not queued, locked, no STOP outcome pending and no START/resume that could
still take effect (90 s settle window). Otherwise it stays `releasing` and
`execution` names the blocker (`stop_unconfirmed`, `start_unconfirmed`,
`cannot_stop_queued`, `status_stale`, `ble_disconnected`). No latch: it
completes as soon as these hold. The charger is left **locked**; the user
unlocks it via the legacy paths/app, as before management. `releasing` is RAM
only: a reboot boots managed/denied with no controller (HA re-adopts and
releases again).

Only `managed` is persisted (NVS key `ev_managed`, written on change). At boot
the controller is none, seq 0 and permission denied: a persisted managed
gateway enforces deny from boot. Firmware before v2 / fresh install: unmanaged.

Every message gets a best-effort, non-retained reply on `<base>/response/desired`:

```json
{"result":"accepted","reason":null,"controller":"3f9a0c1d2e4b5a69","seq":42,
 "adoption":"5d0e9b12"}
```

`result` is `accepted`, `ignored` or `rejected`; `reason` null, `invalid`,
`stale`, `controller_mismatch` or `adoption_mismatch`. `controller`/`seq` echo
the message, or are null when it could not be parsed. `adoption` is the
gateway's epoch after processing the message (also for invalid payloads).

## Gateway → HA: `session_observation` version 2

See [session-observation.md](session-observation.md). Added fields: `managed`,
`controller`, `adoption`, `desired_seq`, `charging_allowed`, `current_limit_a`,
`lease_remaining_ms`, `desired_reason`, `execution`, `last_action`,
`last_action_result`, `last_action_uptime_ms`. `desired_reason`: `unmanaged`,
`released`, `releasing`, `no_controller`, `denied`, `lease_expired`,
`allowed`. Removed: `start_ready`,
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

1. Fresh sample started → STOP. A second STOP only on a started sample taken
   ≥ 90 s after the first STOP was written (acknowledged or not); before that
   LOCK if unlocked, else `stop_unconfirmed`. This rests on the **assumption**
   that a toggle takes effect within 90 s (evidence: one START observed ~59 s
   late); it is not a guarantee. A late first STOP is thus never paired with
   a second one that would toggle charging back on.
2. Not locked → LOCK (`w_lck 1`), then `r_sta` is re-read. Repeated at most
   every 30 s. Written even on a stale status (locking never starts charging).
3. Locked: `status_stale`, `stop_unconfirmed`, `cannot_stop_queued`
   (`st` 3, 8, 10, 18), `start_unconfirmed` (a START/resume written < 90 s
   before the sample) or `idle`.

**Allow** (needs BLE, `r_dat` ≤ 30 s old and no unresolved STOP)

1. UNLOCK, START and resume need an **observed** configured current
   (`r_dat.cur`) equal to `current_limit_a`, from a fresh sample taken after
   the last current write. A written current (acknowledged or not) is never
   evidence. Otherwise `w_mxI` (reductions included; repeated after ≥ 15 s
   with the same value) and `execution: current_unconfirmed`.
2. Locked → UNLOCK (`w_lck 0`), then `r_sta` re-read. Retry ≥ 30 s.
3. `st` 4 and not started → START (`w_cha` start, or `s_cmode {"mode":0}`
   under a manual/schedule override). No second START/resume until a sample
   ≥ 90 s after the write, unless charging is observed (`start_unconfirmed`).
4. Otherwise `idle` (including `st` 3/10/18 under allow).

Every toggle reads a fresh `r_dat` first and is not sent unless it still
qualifies (STOP: started; START/resume: `st` 4 **and** this newest sample's
configured current equal to the required limit; missing or different →
`not_sent`). Every positive write re-checks the
**latest** effective permission under the admission mutex at the dispatch
commitment: still allowed and its `current_limit_a` equal to the observed
configured current the decision relied on (START/resume: the fresh pre-read's;
for `w_mxI`: the value written).
Anything else cancels it (`not_sent`).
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

- Adoption epoch (`adoption`) added to messages, observation and response;
  release is verified by the gateway (`releasing` → `released`).
- `response/desired` echoes null `controller`/`seq` for an unparseable payload.
- Queued statuses are 3, 8, 10 and 18; under allow they are `idle`.
- `st` 6 counts as locked for decisions; its `plug_state` mapping applies only
  to MAX app firmware 6.14.7 with `charger_status` ≤ 60 s old.
- The Power Boost "STOP pending" preemption was removed with the priority
  STOP; Power Boost requests and the executor share the BLE task in order.
- The MQTT buffer was raised from 1024 to 1280 bytes (+256 B heap): the
  worst-case v2 observation is 1094 bytes.

## Limitations

- **BLE down:** the gateway cannot stop. `execution: ble_disconnected`; Power
  Boost and the electrical protection remain the protection.
- **Queued `st` 3/10 (and 8/18):** no toggle is safe (it would start), so the
  charger is locked and a STOP is written on the first started sample, within
  one poll (≈ 10 s) plus the fresh pre-read.
- **Gateway crash/reboot:** execution memory (pending STOP/START) is RAM only.
  A persisted managed gateway boots into deny and stops/locks again.
- **HA loss:** a stop follows the lease expiry (≤ 120 s after receipt of the
  last accepted allow, HA uses 60 s) plus up to one poll interval.
- **Toggle delay:** STOP/START repetition and release completion assume a
  toggle takes effect within 90 s. A slower charger could still act on an old
  toggle afterwards.
- A STOP that was written but not confirmed is reported, not repeated blindly.
- Managed mode is verified only for Pulsar MAX/Plus command semantics.
- Unlocking with a car connected may start charging autonomously.
