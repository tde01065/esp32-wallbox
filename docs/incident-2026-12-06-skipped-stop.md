# Incident, 6 December 2026: a skipped STOP disabled STOP

Pulsar MAX Pro, application firmware 6.14.7, gateway revision `0b03e39`, controlled by
Home Assistant over MQTT.

## What happened

1. The charger was locked and idle (status 6), the gateway guard `idle`.
2. It was unlocked outside the controller with a car connected. Power Boost queued the
   new session: status 10, 0 kW.
3. The controller, with no charging requested, published STOP.
4. The gateway wrote nothing, correctly, and reported `stop-failed`.
5. A STOP published a minute later was rejected by that interlock.
6. The queued session cleared to status 6. The gateway stayed in `stop-failed`, and
   reconciliation needs status 0 or 4, which a locked charger does not report.

No START was outstanding. This is reconstructed from the source and from state recorded
by the controller; there is no gateway log of the BLE traffic.

## Root cause

The toggle guard writes `w_cha` stop only to a started session (status 1 or 2, or at
least 0.5 kW). A STOP it skipped was then recorded as a failed STOP unless the charger
was paused or unplugged at 0 kW. `stop-failed` drops every later STOP, because it exists
to prevent repeating a toggle whose outcome is unknown. Here no toggle had been sent.

## Correction

The branch that turned a skipped STOP into `stop-failed` is deleted. The STOP now
replies `not-charging` and leaves the guard as it was. No state, flag, timer or status
classification was added.

That is sufficient because:

- Nothing was written on this path, so a later STOP is not a repeated toggle. It is
  still checked against a fresh status before it is written.
- A STOP admitted while a START is unresolved never reached the branch: the guard is
  then `stop-pending`, which retains the intent as before.
- A written STOP with a lost or rejected reply, or without a settled outcome, still ends
  in `stop-failed`.

## The controller repeats STOP

For a skipped STOP the gateway keeps no intent. The controller does: while it does not
permit charging, it publishes STOP again for as long as the charger reports an active
status, including queued (10). This relies on the controller being armed and running.
A client that sends STOP once gets no later stop.

**Delay.** The controller repeats an unchanged STOP at most once a minute. If a queued
session starts charging just after a skipped STOP, charging can continue for up to
about 60 s, plus status polling and delivery time, before a STOP is written.

The same applies to a STOP admitted while BLE was down, and to a status reply without a
power reading: when the fresh status then shows no started session, it is not retained.

## Remaining limitations

Not changed by this correction; tracked in [ROADMAP.md](ROADMAP.md).

- **Ambiguous written STOP.** `stop-failed` still drops every STOP, even if charging is
  observed. Nothing the gateway has proves a second toggle is safe. Use the Wallbox app;
  locking does not interrupt ongoing charging.
- **`recovery-required`.** STOP is also dropped here, including when a delayed START
  takes effect. Not observed in production.
- **Status 6 does not settle.** Settlement and reconciliation accept only status 0 or 4
  (plus the legacy codes). A guard that is `charging`, `stop-pending` or `stopping` when
  the session ends in status 6 can keep START blocked. Derived from the source; not
  observed. Status 6 alone does not show that an earlier START cannot still execute.
