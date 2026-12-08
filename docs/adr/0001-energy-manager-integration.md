# ADR 0001 — Energy Manager integration: simplified architecture

**Status:** Accepted 2026-12-03. Supersedes the Gateway ↔ HA v2 architecture
proposals and their G1/G2 implementation assignments (discussed during M3
review, never committed to this repository). Those proposals are historical
only; where they conflict with this ADR, this ADR applies.

**Scope:** the integration between this gateway and the Home Assistant Energy
Manager (EM). [`session-observation.md`](../session-observation.md) remains the
reference for the existing v1 observation fields and M3 evidence.
[`control-owner.md`](../control-owner.md) remains the advisory owner setting.
The Power Boost BAPI protocol is in
[`CHARGER_QUIRKS.md` §7](../CHARGER_QUIRKS.md#7-power-boost--dlm-r_hsh--w_hsh).

## Context

This is residential EV charging optimization, not a safety-critical
distributed transaction system. The owner accepts occasional charging
interruptions, unintended charging cost and manual recovery after unusual
communication failures. The Wallbox and the electrical installation keep their
own hardware protection; existing fuses are the final overcurrent protection.

The earlier proposals added persistent boot generations, controller ownership
acquisition, revocation generations and HA-side duplication of the gateway's
command state machine. Their combined complexity across two repositories was
disproportionate to the failures they addressed.

On 2026-12-03 physical testing verified that DLM ("Power Boost") can be read,
enabled and disabled over BLE on the tested charger (see CHARGER_QUIRKS §7).
This makes a local Power Boost fallback a promising, proportionate safeguard
against HA-managed load balancing silently stopping. Its effectiveness remains
subject to physical commissioning.

## Decision

### Responsibilities

| Home Assistant (EM) | Gateway |
|---|---|
| Charging permission | BLE communication |
| Schedules and economic optimization | Hardware-specific command execution |
| Household load balancing | Existing command interlocks (stop guard, resume latch) |
| Desired charging current | Physical command verification (fresh readback) |
| User-facing controls and diagnostics | Command readiness |
| | Power Boost configuration and local Power Boost fallback |

HA does not duplicate the gateway's command execution state machine. HA sends
intent; the gateway executes, verifies and reports.

### Complexity budget

Every new mechanism in either repository must state:

1. the concrete failure it prevents;
2. the practical consequence of that failure;
3. why existing mechanisms are insufficient;
4. why a simpler solution is insufficient;
5. what existing complexity it removes.

For rare ambiguous failures prefer a visible fault, suspended automation and
manual recovery over automatic recovery. Total complexity across both
repositories should decrease.

### Minimal integration contract

Uses the existing MQTT infrastructure and PubSubClient. Existing topics stay
unchanged during migration.

**Observation** — one envelope: the existing non-retained
`<base>/session_observation`, extended additively. Consumers ignore unknown
fields; `version` increments only if an existing field changes meaning.
Retained/kept: `boot_id`, `link_epoch`, `sequence`, per-sample source
`*_uptime_ms` timestamps, plug/`st`/`s`/lock state. Added:

- configured current `r_dat.cur` and measured charger phase currents
  `r_dat.L1`–`L3` (deci-A), with their `r_dat` sample time;
- Power Boost `enabled` and configured `limit_a` from a fresh `r_hsh`, with
  its own sample time;
- gateway readiness (BLE linked, fresh samples, no latched fault, interlocks
  clear).

**Source mapping correction:** charger phase currents come from `r_dat`
L1–L3. `r_dca` is the household/grid meter and must not be used as charger
current. The earlier proposal had this inverted.

**Commands** — typed MQTT commands with an optional client `id`, echoed in a
simple result (`accepted`/`rejected`/`verified`/`failed` with reason). Results
are best effort over QoS 0; HA confirms physical outcome from observations,
not from the result alone.

**Required safeguards** — simple duplicate rejection (`boot_id` + `sequence`;
command `id` when present), receive-time freshness checks on each sample, and
conservative startup/reconnect behaviour: after a gateway restart, BLE
reconnect or MQTT reconnect the observation is unknown until fresh samples
arrive, and HA suspends automation until then. If restart leaves fresh state
too slow to obtain, a lightweight on-demand sample request may be added under
the complexity budget; it is not part of this ADR.

### Power Boost fallback (heartbeat watchdog)

- EM publishes a periodic non-retained heartbeat only while it can actually
  perform valid load balancing, including valid electrical inputs; HA process
  availability alone is not enough.
- The gateway tracks the last heartbeat on its local monotonic clock. MQTT
  loss is heartbeat loss: once configured, the watchdog works without MQTT.
- On expiry with Power Boost disabled, the gateway writes `w_hsh` with the
  positive configured limit through the existing BLE queue and verifies with
  a fresh `r_hsh`. Failure is visible in diagnostics and retried on the
  existing poll schedule.
- The gateway never disables Power Boost when heartbeats resume. Returning to
  HA-managed load balancing is an explicit HA command, accepted only with a
  fresh heartbeat, and verified by `r_hsh`.
- A gateway restart never disables Power Boost.
- The gateway does not implement its own load-balancing algorithm.

### Deferred mechanisms

Not introduced unless a concrete remaining failure demonstrates need:

| Mechanism | Why deferred |
|---|---|
| Persistent boot generation | Random `boot_id` distinguishes boots but does not establish their order. Conservative reconnect handling and rejection of obsolete observations are required. Persistent boot generation is deferred unless simpler measures prove insufficient. |
| Controller ownership acquisition | Single EM consumer; `control_owner` is sufficient. |
| Revocation generations | Restart/reconnect → unknown → suspend covers the case. |
| Extensive command history | Correlated result + observation is enough to diagnose. |
| Exactly-once execution | Duplicate rejection + verified readback; manual recovery for the rest. |
| New HA custom integration | Existing MQTT packages suffice. |
| General distributed control protocol | Out of proportion to a single charger. |

## Implementation sequence

Small, independently reviewable changes:

1. Document the verified Power Boost protocol; supersede earlier proposals
   (this ADR).
2. Gateway: typed local Power Boost control with fresh `r_hsh` readback.
3. Gateway: correct M3-F09 resume-guard behaviour after an externally stopped,
   previously verified charging session.
4. Gateway: simplified observation and readiness contract.
5. HA: complete M3-F08 and M3-F10.
6. Integrated charging commissioning with Power Boost enabled.
7. Gateway + HA: Power Boost heartbeat watchdog, then commission it.
8. Only then consider commissioning HA-managed load balancing with Power
   Boost disabled.

Status, 8 December 2026: step 6 is **incomplete**; see
[commissioning status](../session-observation.md#commissioning-status-8-december-2026-incomplete).
It remains a precondition for commissioning steps 7 and 8. Step 33 in the
project's step numbering covers the watchdog (step 7) with the coordinated
communication interruption acceptance, and Step 34 covers Power Boost removal
(step 8). Both are deferred; Step 33's detailed scope awaits architecture review.
No deployment is authorized. The watchdog restores Power Boost; it cannot stop
charging during BLE loss, gateway failure or reboot.

Open architecture finding for Steps 33 and 34: in one event the charger queued
(`st` 10) while a phase other than the charging phase was over the Power Boost
limit and Home Assistant, watching only the charging phase, still reported
headroom. It is not a verified protocol rule. The watchdog and any Power Boost
removal assessment must consider single-phase versus all-phase protection, phase
identification and unexpected phase changes, overload on non-charging phases,
measurement disagreement and freshness, failure behaviour including the retained
STOP limitations, and the protections Power Boost currently provides.

Step 4 is implemented; the authoritative contract is in
[`session-observation.md`](../session-observation.md#mqtt-contract-version-1).
It narrows two points above: charging command results report
`accepted`/`rejected`/`not_dispatched`/`dispatched`/`failed` and never
`verified` (physical outcome comes from observations), and a Power Boost sample
from the current BLE link survives an MQTT reconnect with its original sample
time. Command `id`s are echoed but not deduplicated by the gateway.

M3-F07 stays merged. HA PR #65 stays blocked until steps 2–4 provide the
simplified evidence and control contract.

Step 2 is implemented as typed `cmd/power_boost` (`read`/`enable`/`disable`);
the contract is in the README "Power Boost (DLM) control" section.

Step 3 corrects M3-F09 (reproduced 2 December 2026 on gateway `e328961`,
WB1041051 firmware 6.14.7, Power Boost on, locked). A verified locked START
that was stopped from the Wallbox app settled into `policy-waiting`; the app
STOP's later `control_mode=1` reading then turned it into `unresolved`, and
the next START needed `recover_resume`. The guard now remembers whether
charging was physically observed since the START was sent (reset by the next
START). With that evidence and two consecutive settled zero-power readings,
the override reading returns the interlock to `idle`; without it the existing
`unresolved` protection applies unchanged. No timeout, automatic START or
automatic recovery is added. Physical commissioning of the corrected path is
still required (see the README "Starting from a manual/schedule override" section).

## Accepted limitations

- The fallback cannot act while the ESP32 has failed.
- BLE loss delays any configuration change until the link returns.
- Physical effectiveness of re-enabled DLM under load is not yet commissioned.
- Verified `r_hsh`/`w_hsh` semantics apply only to the tested charger and
  firmware.
- Unusual communication failures may need manual recovery; that is accepted.
- The fallback is not a guarantee against every failure. Existing fuses remain
  the final overcurrent protection.

## Remaining physical commissioning

- DLM actually limits charging current under household load after
  re-enabling (steps 6 and 7). No phase is overloaded deliberately to show this.
  One queue event is the only evidence; partial limiting, reaction time, phase
  rule and the effect of enabling during an active session are unobserved.
- Watchdog expiry restores and verifies Power Boost with MQTT down, with HA
  down, and with EM inputs invalid (step 7).
- Gateway restart and BLE reconnect leave Power Boost state unchanged (step 7).
- HA-managed balancing with Power Boost disabled (step 8, separate approval).
