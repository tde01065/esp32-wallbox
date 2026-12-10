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

Resolved structurally by the desired-state contract v2
([desired-state-contract.md](desired-state-contract.md)), which deletes the resume
guard, `stop-failed`, `recovery-required` and settlement:

- **Ambiguous written STOP.** No latch drops STOP any more. A written STOP whose outcome
  is unknown is reported (`last_action_result: unacknowledged`,
  `execution: stop_unconfirmed`). It is written again only on a sample taken at least
  90 s after the first STOP that still shows a started session, so a first STOP that
  takes effect late (a ~59 s delayed START was observed) is never followed by a second
  toggle that would resume charging. This assumes a toggle takes effect within 90 s;
  it is not a guarantee. It is never written to status 4.
- **`recovery-required`.** Deleted. A delayed START (observed ~59 s) is handled by the
  level-triggered executor: under deny, the first started sample gets a STOP; under
  allow no second START is written within 90 s unless charging is observed, and
  UNLOCK/START need a configured current read back after the last current write.
- **Status 6 does not settle.** There is no settlement. Status 6 counts as locked; a
  deny is then `idle` (or `cannot_stop_queued` for 3/8/10/18) and an allow unlocks.
- **Controller repeats STOP.** No longer needed: the gateway holds the deny itself and
  writes STOP on the first fresh started sample (≤ one 10 s poll), with the charger
  locked meanwhile. The incident sequence is replayed in `tests/desired_state.py`
  (`incident-2026-12-06`).

Still open:

- A queued session (status 3/10) cannot be cancelled by a toggle; it is locked and
  stopped once it starts (one poll ≈ 10 s plus the fresh pre-read).
- With BLE down the gateway cannot stop (`execution: ble_disconnected`); Power Boost and
  the electrical protection remain.
- Gateway reboot loses the pending STOP/START memory; a managed gateway boots denied.
- After HA loss, charging stops after the lease (≤ 60 s as HA publishes it) plus a poll.
