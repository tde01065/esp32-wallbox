#include "wb_ble.h"
#include "wb_cmd.h"

#include <cassert>
#include <cstring>
#include <initializer_list>
#include <string>

namespace {
using State = wb_resume_guard::Guard::State;
const char* ack = "{\"r\":null}";
const char* paused = "{\"r\":{\"st\":4,\"cp\":0}}";
const char* waiting = "{\"r\":{\"st\":2,\"cp\":0}}";
const char* charging = "{\"r\":{\"st\":1,\"cp\":2.46}}";
const char* automatic = "{\"r\":{\"control_mode\":0}}";
const char* overridden = "{\"r\":{\"control_mode\":1}}";

bool has(const String& result, const char* text) {
    return result.find(text) != String::npos;
}

void startResume(WallboxBLE& ble, const char* result = ack, const char* preflight = paused) {
    assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
    ble.expect("r_dat", "null", preflight);
    ble.expect("s_cmode", "{\"mode\":0}", result);
    ble.drain();
    assert(ble.expected.empty());
}

const char* queued = "{\"r\":{\"st\":10,\"cp\":0}}";  // Queued by Power Boost.
const char* lockedIdle = "{\"r\":{\"st\":6,\"cp\":0,\"s\":0}}";
// Power reported below the 0.5 kW charging threshold but not yet zero.
const char* decaying = "{\"r\":{\"st\":4,\"cp\":0.3}}";

void localResumeAccepted(WallboxBLE& ble) {
    // An explicit locked START is planned as s_cmode {"mode":0}.
    assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
    ble.expect("r_dat", "null", paused);
    ble.expect("s_cmode", "{\"mode\":0}", ack);
    assert(has(ble.drain(), "\"accepted\""));
    assert(ble._resumeGuard.state() == State::Pending);
    assert(ble.expected.empty());
}

void verifiedLockedStart(WallboxBLE& ble) {
    // Policy and status readings arrive on independent polls.
    localResumeAccepted(ble);
    ble._observeResumePolicy(automatic);
    ble._observeResume(paused);
    ble._observeResumePolicy(automatic);
    assert(ble._resumeGuard.state() == State::PolicyWaiting);
    ble._observeResume(waiting);
    ble._observeResume(charging);  // Physical verification: power above 0.5 kW.
    assert(ble._resumeGuard.state() == State::Charging);
}

// One poll through the production read (retry and blip debounce), then the
// _pollStatus feed: only a storable reply reaches the cache and the guard.
void statusPoll(WallboxBLE& ble, std::initializer_list<const char*> replies) {
    for (const char* reply : replies) ble.expect("r_dat", "null", reply);
    const auto poll = ble._readPolledStatus();
    assert(ble.expected.empty());
    if (!poll.status.isEmpty()) {
        ble._cachedStatusJson = poll.status;
        ble._observeResume(poll.status);
    }
}

// The production loop order for a lost link: the disconnect handling runs on
// every tick while down, then a successful reconnect.
void dropAndReconnect(WallboxBLE& ble) {
    ble.connected = false;
    ble._invalidateChargeRequestsOnDisconnect();
    ble._invalidateChargeRequestsOnDisconnect();
    ble.connected = true;
    ble._chargeLinkInvalidated = false;
    ble._chargeReconnected();
}

void recover(WallboxBLE& ble, const char* status = paused) {
    assert(ble.enqueueRequest("gw_reconcile", "\"confirmed\""));
    ble.expect("r_dat", "null", status);
    assert(has(ble.drain(), "\"reconciling\""));
    assert(ble._resumeGuard.state() == State::Reconciling);
}
}

int runChargeScenario(const std::string& scenario) {
    WallboxBLE ble;
    if (scenario == "queue-stop-wins") {
        // Use the real planner and admission with a paused cache and idle guard.
        // Neither the override nor the normal-start case may discard STOP.
        for (bool overridden : {true, false}) {
            WallboxBLE& b = overridden ? wallboxBLE : ble;
            wallboxBLE.paused = overridden;
            const auto start = wb_cmd::buildCommand("start", "", "", "", "");
            assert(start.outcome == wb_cmd::Plan::ENQUEUE);
            assert(b.enqueueRequest(start.met.c_str(), start.par.c_str()));
            assert(b.enqueueRequest(start.met.c_str(), start.par.c_str()));
            const auto stop = wb_cmd::buildCommand("stop", "", "", "", "");
            assert(stop.outcome == wb_cmd::Plan::ENQUEUE);
            assert(b._resumeGuard.state() == State::Idle);
            assert(b.enqueueRequest(stop.met.c_str(), stop.par.c_str()));
            nativeNow += 300000;  // Queue can be delayed arbitrarily.
            b.expect("r_dat", "null", paused);
            assert(has(b.drain(), "not-charging"));
            assert(has(b.drain(), "cancelled"));
            assert(has(b.drain(), "cancelled"));
            assert(b.wire.size() == 1);  // Only a read; no START or resume sent.
            assert(b.queue.empty() && b.expected.empty());
            b.paused = false;
            assert(b.enqueueRequest("w_cha", "1"));  // A new later intent is distinct.
            b.expect("r_dat", "null", paused);
            b.expect("w_cha", "1", ack);
            b.drain();
            assert(b._resumeGuard.state() == State::Pending);
        }
    } else if (scenario == "cancel-during-preflight") {
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        ble.expect("r_dat", "null", paused, [&] {
            assert(ble.enqueueRequest("w_cha", "2"));
        });
        assert(has(ble.drain(), "cancelled"));
        ble.expect("r_dat", "null", paused);
        ble.drain();
        assert(ble.wire.size() == 2);
        assert(ble._resumeGuard.state() == State::Idle);
        assert(ble.expected.empty());
    } else if (scenario == "stop-during-resume-write") {
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        ble.expect("r_dat", "null", paused);
        ble.expect("s_cmode", "{\"mode\":0}", ack, [&] {
            assert(ble.enqueueRequest("w_cha", "2"));
        });
        ble.drain();
        assert(ble._resumeGuard.state() == State::StopPending);
        ble.expect("r_dat", "null", paused);
        assert(has(ble.drain(), "stop-pending"));
        // A later ON must not undo the admitted stop, even after override clears.
        assert(ble.enqueueRequest("w_cha", "1"));
        assert(has(ble.drain(), "interlocked"));
        ble.expect("r_dat", "null", waiting);
        ble.expect("w_cha", "2", ack);
        ble._observeResume(waiting);
        assert(ble._resumeGuard.state() == State::Stopping);
        ble._observeResume(paused);
        assert(ble._resumeGuard.blocksStart());
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
        assert(ble.expected.empty());
    } else if (scenario == "stop-during-normal-start") {
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack, [&] {
            assert(ble.enqueueRequest("w_cha", "2"));
        });
        ble.drain();
        assert(ble._resumeGuard.state() == State::StopPending);
        ble.expect("r_dat", "null", paused);
        ble.drain();
        ble.expect("r_dat", "null", waiting);
        ble.expect("w_cha", "2", ack);
        ble._observeResume(waiting);
        assert(ble._resumeGuard.state() == State::Stopping);
        assert(ble.expected.empty());
    } else if (scenario == "duplicate-resume-charging") {
        // The second resume was admitted before confirmation, so it must also
        // be suppressed at execution, not just by an admission snapshot.
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        ble.expect("r_dat", "null", paused);
        ble.expect("s_cmode", "{\"mode\":0}", ack);
        ble.drain();
        ble._observeResume(charging);
        ble.paused = true;  // r_lse/override cache has not caught up.
        assert(has(ble.drain(), "\"charging\""));
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.enqueueRequest("w_cha", "1"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.wire.size() == 2);
        // A single paused blip cannot drop confirmed-charging protection.
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Charging);
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        ble.drain();
        assert(ble.wire.size() == 2);
        // Even after restart/without our own prior resume, a fresh active
        // session must not receive the old defensive stop.
        WallboxBLE external;
        assert(external.enqueueRequest("s_cmode", "{\"mode\":0}"));
        external.expect("r_dat", "null", charging);
        assert(has(external.drain(), "\"charging\""));
        assert(external.wire.size() == 1);
        WallboxBLE handshake;
        handshake.paused = true;
        assert(handshake.enqueueRequest("s_cmode", "{\"mode\":0}"));
        handshake.expect("r_dat", "null", waiting);
        handshake.expect("s_cmode", "{\"mode\":0}", ack);
        assert(has(handshake.drain(), "\"accepted\""));
        assert(handshake.wire.size() == 2);
    } else if (scenario == "operator-recovery") {
        startResume(ble, "");
        assert(ble._resumeGuard.state() == State::Failed);
        ble._observeResume(paused);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Failed);
        auto p = wb_cmd::buildCommand("recover_resume", "", "", "", "");
        assert(p.outcome == wb_cmd::Plan::RESPOND && p.statusCode == 400);
        p = wb_cmd::buildCommand("recover_resume", "confirmed", "", "", "");
        assert(p.met == "gw_reconcile" && p.par == "\"confirmed\"");
        recover(ble);
        assert(ble._resumeGuard.blocksStart());  // One paused reading is insufficient.
        assert(ble.enqueueRequest("w_cha", "1"));  // ON during recovery stays rejected.
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Idle);
        assert(has(ble.drain(), "interlocked"));
        // Only a new, explicit post-reconciliation start can reach the wire.
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack);
        ble.drain();
        ble._observeResume(charging);
        assert(ble._resumeGuard.state() == State::Charging);
        assert(ble.expected.empty());
    } else if (scenario == "recovery-fail-closed") {
        startResume(ble, "{\"error\":{\"code\":6}}");
        for (const char* invalid : {"", "{}", "{\"r\":{\"st\":4}}",
                                    "{\"r\":{\"st\":4,\"cp\":null}}", waiting, charging}) {
            assert(ble.enqueueRequest("gw_reconcile", "\"confirmed\""));
            ble.expect("r_dat", "null", invalid);
            assert(has(ble.drain(), "\"error\""));
            assert(ble._resumeGuard.state() == State::Failed);
        }
        recover(ble);
        ble._observeResume("");
        assert(ble._resumeGuard.state() == State::Failed);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Failed);
        recover(ble);
        ble._observeResume("{\"r\":{\"st\":0,\"cp\":0}}");  // Not the same settled state.
        assert(ble._resumeGuard.state() == State::Failed);
        recover(ble);
        ble._resumeGuard.tick(nativeNow + wb_resume_guard::Guard::kUnresolvedMs);
        assert(ble._resumeGuard.state() == State::Failed);  // Timeout revokes, never releases.
        recover(ble, "{\"r\":{\"st\":0,\"cp\":0}}");
        ble._observeResume("{\"r\":{\"st\":0,\"cp\":0}}");
        assert(ble._resumeGuard.state() == State::Idle);
    } else if (scenario == "recover-unresolved-stop") {
        WallboxBLE resolved;
        startResume(resolved);
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        resolved._resumeGuard.tick(nativeNow);
        assert(resolved._resumeGuard.state() == State::Unresolved);
        recover(resolved);
        resolved._observeResume(paused);
        assert(resolved._resumeGuard.state() == State::Idle);

        WallboxBLE settledStop;
        startResume(settledStop);
        assert(settledStop.enqueueRequest("w_cha", "2"));
        settledStop.expect("r_dat", "null", paused);
        settledStop.drain();
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        settledStop._resumeGuard.tick(nativeNow);
        assert(settledStop._resumeGuard.state() == State::StopUnresolved);
        recover(settledStop);
        settledStop._observeResume(paused);
        assert(settledStop._resumeGuard.state() == State::Idle);

        startResume(ble);
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        ble._resumeGuard.tick(nativeNow);
        assert(ble._resumeGuard.state() == State::Unresolved);
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", paused);
        ble.drain();
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        ble._resumeGuard.tick(nativeNow);
        assert(ble._resumeGuard.state() == State::StopUnresolved);
        recover(ble);
        // Active status invalidates recovery and preserves the pending stop.
        ble.expect("r_dat", "null", waiting);
        ble.expect("w_cha", "2", "");
        ble._observeResume(waiting);
        assert(ble._resumeGuard.state() == State::StopFailed);
        recover(ble);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Idle);
        assert(ble.expected.empty());
    } else if (scenario == "stop-cancels-recovery") {
        startResume(ble, "");
        assert(ble.enqueueRequest("gw_reconcile", "\"confirmed\""));
        ble.expect("r_dat", "null", paused, [&] {
            assert(ble.enqueueRequest("w_cha", "2"));
        });
        assert(has(ble.drain(), "\"error\""));
        assert(ble._resumeGuard.state() == State::Failed);
        ble.expect("r_dat", "null", paused);
        ble.drain();
        assert(ble._resumeGuard.state() == State::StopPending);
        WallboxBLE armed;
        startResume(armed, "");
        recover(armed);
        assert(armed.enqueueRequest("w_cha", "2"));
        // The later STOP wins even before it reaches the BLE dispatcher.
        armed._observeResume(paused);
        assert(armed._resumeGuard.state() == State::Failed);
        armed.expect("r_dat", "null", paused);
        armed.drain();
        assert(armed._resumeGuard.state() == State::StopPending);
    } else if (scenario == "admission-failure-and-normal-paths") {
        ble.queueFull = true;
        assert(ble.enqueueRequest("w_cha", "1") == 0);
        assert(ble.enqueueRequest("w_cha", "2") != 0);
        assert(ble.enqueueRequest("gw_reconcile", "\"confirmed\"") == 0);
        assert(ble._chargeGeneration.load() == 1);
        assert(ble._resumeGuard.state() == State::Idle);
        ble.expect("r_dat", "null", paused);
        ble.drain();
        ble.queueFull = false;
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack);
        ble.drain();
        assert(ble._resumeGuard.state() == State::Pending);
        ble._observeResume(charging);
        assert(ble._resumeGuard.state() == State::Charging);
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", ack);
        ble.drain();
        assert(ble.enqueueRequest("w_cha", "2"));
        assert(has(ble.drain(), "\"stopping\""));
        ble._observeResume(paused);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Idle);
        WallboxBLE plus;
        plus.plus = true;
        assert(plus.enqueueRequest("w_cha", "0"));
        plus.expect("r_dat", "null", charging);
        plus.expect("w_cha", "0", ack);
        plus.drain();
        WallboxBLE unreadable;
        assert(unreadable.enqueueRequest("w_cha", "1"));
        unreadable.expect("r_dat", "null", "{}");
        assert(has(unreadable.drain(), "\"error\""));
        assert(unreadable.wire.size() == 1);
        assert(ble.expected.empty() && plus.expected.empty());
    } else if (scenario == "disconnect-reconnect") {
        assert(ble.enqueueRequest("w_cha", "1"));
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        ble.connected = false;
        ble._invalidateChargeRequestsOnDisconnect();
        assert(!ble.enqueueRequest("w_cha", "1"));
        assert(!ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        ble.connected = true;
        ble._chargeLinkInvalidated = false;
        assert(has(ble.drain(), "cancelled"));
        assert(has(ble.drain(), "cancelled"));
        assert(ble.wire.empty());
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack);
        ble.drain();
        assert(ble.wire.size() == 2);
    } else if (scenario == "offline-stop-priority") {
        assert(ble.enqueueRequest("w_cha", "1"));
        for (int i = 0; i < 5; ++i) assert(ble.enqueueRequest("r_dat", "null"));
        ble.connected = false;
        assert(ble.enqueueRequest("w_cha", "2"));
        ble._invalidateChargeRequestsOnDisconnect();
        ble.connected = true;
        ble._chargeLinkInvalidated = false;
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", ack);
        assert(has(ble.drain(), "\"stopping\""));
        assert(has(ble.drain(), "cancelled"));
        assert(ble.wire.size() == 2 && ble.queue.size() == 5);
        assert(ble._resumeGuard.state() == State::Stopping);
    } else if (scenario == "full-queue-stop") {
        assert(ble.enqueueRequest("w_cha", "1"));
        for (int i = 0; i < 5; ++i) assert(ble.enqueueRequest("r_dat", "null"));
        assert(ble.enqueueRequest("w_cha", "2"));
        assert(!ble.enqueueRequest("w_cha", "2")); // Existing STOP remains pending.
        ble.expect("r_dat", "null", paused);
        assert(has(ble.drain(), "not-charging"));
        assert(has(ble.drain(), "cancelled"));
        assert(ble.wire.size() == 1 && ble.queue.size() == 5);
    } else if (scenario == "positive-expiry") {
        for (const char* met : {"w_cha", "s_cmode"}) {
            WallboxBLE b;
            assert(b.enqueueRequest(met, strcmp(met, "w_cha") == 0 ? "1" : "{\"mode\":0}"));
            nativeNow += WallboxBLE::kPositiveValidityMs;
            assert(has(b.drain(), "expired"));
            assert(b.wire.empty());
            WallboxBLE longWait;
            assert(longWait.enqueueRequest("w_cha", "1"));
            nativeNow += (uint64_t{1} << 32) + 1;
            assert(has(longWait.drain(), "expired"));
            assert(longWait.wire.empty());
        }
        WallboxBLE b;
        nativeNow = UINT32_MAX - 1000;
        assert(b.enqueueRequest("w_cha", "1"));
        nativeNow += WallboxBLE::kPositiveValidityMs;
        assert(has(b.drain(), "expired"));
        assert(b.wire.empty());
        WallboxBLE during;
        assert(during.enqueueRequest("w_cha", "1"));
        during.expect("r_dat", "null", paused, [&] {
            nativeNow += WallboxBLE::kPositiveValidityMs;
        });
        assert(has(during.drain(), "expired"));
        assert(during.wire.size() == 1);
        WallboxBLE resume;
        assert(resume.enqueueRequest("s_cmode", "{\"mode\":0}"));
        resume.expect("r_dat", "null", paused, [&] {
            nativeNow += WallboxBLE::kPositiveValidityMs;
        });
        assert(has(resume.drain(), "expired"));
        assert(resume.wire.size() == 1 && resume._resumeGuard.state() == State::Idle);
    } else if (scenario == "deferred-stop-unconfirmed") {
        ble.connected = false;
        assert(ble.enqueueRequest("w_cha", "2"));
        ble._invalidateChargeRequestsOnDisconnect();
        ble.connected = true;
        ble._chargeLinkInvalidated = false;
        ble.expect("r_dat", "null", "{}");
        assert(has(ble.drain(), "\"error\""));
        assert(ble._resumeGuard.state() == State::StopUnsent);
        assert(ble.enqueueRequest("w_cha", "1"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.wire.size() == 1);
        WallboxBLE lostAck;
        assert(lostAck.enqueueRequest("w_cha", "2"));
        lostAck.expect("r_dat", "null", charging);
        lostAck.expect("w_cha", "2", "");
        assert(has(lostAck.drain(), "stop-failed"));
        assert(lostAck.enqueueRequest("w_cha", "2"));
        assert(has(lostAck.drain(), "stop-failed"));
        lostAck.connected = false;
        lostAck._invalidateChargeRequestsOnDisconnect();
        lostAck.connected = true;
        lostAck._chargeReconnected();
        nativeNow += 16000;
        lostAck._observeResume(paused);
        lostAck._observeResume(charging);
        assert(lostAck.enqueueRequest("w_cha", "2"));
        assert(has(lostAck.drain(), "stop-failed"));
        assert(lostAck._resumeGuard.state() == State::StopFailed);
        assert(lostAck.wire.size() == 2);  // No second toggle.
        WallboxBLE queuedBeforeLoss;
        assert(queuedBeforeLoss.enqueueRequest("w_cha", "2"));
        queuedBeforeLoss.connected = false;
        queuedBeforeLoss._invalidateChargeRequestsOnDisconnect();
        assert(queuedBeforeLoss._priorityStop.stopDeferred);
        queuedBeforeLoss.connected = true;
        queuedBeforeLoss._isZentri = true;
        queuedBeforeLoss._chgProject = "";
        assert(has(queuedBeforeLoss.drain(), "legacy status"));
        assert(queuedBeforeLoss.wire.empty());
        assert(queuedBeforeLoss._resumeGuard.state() == State::StopFailed);
        for (const char* uncertain : {"{\"r\":{\"st\":4}}",
                                      "{\"r\":{\"st\":4,\"cp\":0.3}}",
                                      "{\"r\":{\"st\":18,\"cp\":0}}"}) {
            WallboxBLE uncertainStop;
            uncertainStop.connected = false;
            assert(uncertainStop.enqueueRequest("w_cha", "2"));
            uncertainStop._invalidateChargeRequestsOnDisconnect();
            uncertainStop.connected = true;
            uncertainStop.expect("r_dat", "null", uncertain);
            assert(has(uncertainStop.drain(), "not-charging"));
            assert(uncertainStop._resumeGuard.state() == State::Idle);
            assert(uncertainStop.wire.size() == 1);
        }
    } else if (scenario == "start-during-priority-stop") {
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", paused, [&] {
            assert(ble.enqueueRequest("w_cha", "1"));
        });
        assert(has(ble.drain(), "not-charging"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.wire.size() == 1);
    } else if (scenario == "dispatch-boundary") {
        for (const char* met : {"w_cha", "s_cmode"}) {
            for (bool expire : {false, true}) {
                WallboxBLE b;
                const char* par = strcmp(met, "w_cha") == 0 ? "1" : "{\"mode\":0}";
                assert(b.enqueueRequest(met, par));
                b.expect("r_dat", "null", paused);
                b.beforeCommit = [&] {
                    if (expire) nativeNow += WallboxBLE::kPositiveValidityMs;
                    else assert(b.enqueueRequest("w_cha", "2"));
                };
                assert(has(b.drain(), expire ? "expired" : "cancelled"));
                assert(b.wire.size() == 1 && b.wire[0].first == "r_dat");
                assert(b._resumeGuard.state() == State::Idle);
                if (!expire) {
                    b.expect("r_dat", "null", paused);
                    assert(has(b.drain(), "not-charging"));
                }
            }
        }
    } else if (scenario == "claimed-stop-disconnect") {
        assert(ble.enqueueRequest("w_cha", "2"));
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused, [&] {
            ble.connected = false;
            ble._invalidateChargeRequestsOnDisconnect();
        });
        assert(has(ble.drain(), "stop-unsent"));
        assert(ble._resumeGuard.state() == State::StopUnsent);
        assert(ble.wire.size() == 1);
        ble.connected = true;
        ble._chargeLinkInvalidated = false;
        ble._chargeReconnected();
        assert(ble._resumeGuard.stopPending());
        assert(has(ble.drain(), "cancelled"));
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", ack);
        ble._observeResume(charging);
        assert(ble._resumeGuard.state() == State::Stopping);
        assert(ble.wire.size() == 3);
    } else if (scenario == "stop-after-commit") {
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack);
        ble.afterCommit = [&] { assert(ble.enqueueRequest("w_cha", "2")); };
        ble.drain();
        assert(ble.wire.size() == 2);
        assert(ble._resumeGuard.stopPending());
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", ack);
        assert(has(ble.drain(), "stopping"));
        assert(ble.wire.size() == 4);
    } else if (scenario == "delayed-start-recovery" || scenario == "raced-start-lost-ack") {
        for (const char* met : {"w_cha", "s_cmode"}) {
            WallboxBLE b;
            const char* par = strcmp(met, "w_cha") == 0 ? "1" : "{\"mode\":0}";
            assert(b.enqueueRequest(met, par));
            b.expect("r_dat", "null", paused);
            b.expect(met, par, scenario == "raced-start-lost-ack" ? "" : ack);
            b.afterCommit = [&] {
                assert(b.enqueueRequest("w_cha", "2"));
                assert(b._resumeGuard.recoveryRequired());
            };
            b.drain();
            assert(b._resumeGuard.state() == State::StopPending);
            assert(has(b._resumeGuard.reply(), "\"stop\":\"requested\""));
            b.expect("r_dat", "null", waiting);
            b.expect("w_cha", "2", ack);
            assert(has(b.drain(), "\"stop\":\"submitted\""));
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Stopping);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::RecoveryRequired);
            const auto writes = b.wire.size();
            b._observeResume(charging);
            b._observeResumePolicy(automatic);
            b._observeResumePolicy(automatic);
            b._resumeGuard.tick(millis() + wb_resume_guard::Guard::kUnresolvedMs);
            assert(b._resumeGuard.state() == State::RecoveryRequired);
            assert(has(b._resumeGuard.reply(), "\"earlier_start\":\"unresolved\""));
            for (const char* positive : {"w_cha", "s_cmode"}) {
                assert(b.enqueueRequest(positive, strcmp(positive, "w_cha") == 0 ? "1" : "{\"mode\":0}"));
                assert(has(b.drain(), "interlocked"));
            }
            assert(b.enqueueRequest("w_cha", "2"));
            assert(has(b.drain(), "recovery-required"));
            assert(b.wire.size() == writes);  // No repeated STOP toggle.
            assert(b.enqueueRequest("gw_reconcile", "\"unconfirmed\""));
            assert(has(b.drain(), "confirmation required"));
            assert(b._resumeGuard.recoveryRequired());
            recover(b);
            assert(b._resumeGuard.recoveryRequired());
            assert(b.enqueueRequest("w_cha", "1"));
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Idle);
            assert(!b._resumeGuard.recoveryRequired());
            assert(has(b.drain(), "interlocked"));
            assert(b.wire.size() == writes + 1);
            assert(b.wire.back().first == "r_dat");  // Recovery only reads.
            assert(b.expected.empty());
        }
    } else if (scenario == "race-admitted-before-evidence") {
        startResume(ble);
        assert(ble.enqueueRequest("w_cha", "2"));
        // A poll already in progress may finish after admission but before
        // the priority request is claimed. Its evidence cannot erase the race.
        ble._observeResume(charging);
        assert(ble._resumeGuard.recoveryRequired());
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", "");
        assert(has(ble.drain(), "\"recovery\":\"required\""));
        assert(ble._resumeGuard.state() == State::StopFailed);
        ble._observeResume(paused);
        ble._observeResume(paused);
        ble._observeResume(charging);
        assert(ble.enqueueRequest("w_cha", "2"));
        assert(has(ble.drain(), "stop-failed"));
        assert(ble._resumeGuard.recoveryRequired());
        assert(ble.wire.size() == 4);
    } else if (scenario == "raced-start-disconnect") {
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", "");
        ble.afterCommit = [&] {
            ble.connected = false;
            ble._invalidateChargeRequestsOnDisconnect();
            assert(ble.enqueueRequest("w_cha", "2"));
        };
        ble.drain();
        assert(ble._resumeGuard.recoveryRequired());
        ble.connected = true;
        ble._chargeLinkInvalidated = false;
        ble._chargeReconnected();
        ble.expect("r_dat", "null", waiting);
        ble.expect("w_cha", "2", ack);
        assert(has(ble.drain(), "stopping"));
        ble._observeResume(paused);
        ble._observeResume(paused);
        ble._observeResume(charging);
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
        assert(ble.wire.size() == 4);
    } else if (scenario == "raced-recovery-revoked") {
        startResume(ble);
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", waiting);
        ble.expect("w_cha", "2", ack);
        ble.drain();
        ble._observeResume(paused);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
        recover(ble);
        ble._observeResume(charging);
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
        recover(ble);
        assert(ble.enqueueRequest("w_cha", "2"));
        ble._observeResume(paused);
        assert(ble._resumeGuard.recoveryRequired());
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
        assert(has(ble.drain(), "recovery-required"));
        recover(ble);
        ble._resumeGuard.tick(millis() + wb_resume_guard::Guard::kUnresolvedMs);
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
    } else if (scenario == "stop-commit-disconnect") {
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", charging);
        ble.beforeCommit = [&] {
            ble.connected = false;
            ble._invalidateChargeRequestsOnDisconnect();
        };
        assert(has(ble.drain(), "stop-unsent"));
        assert(ble.wire.size() == 1);
        ble.connected = true;
        ble._chargeReconnected();
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", ack);
        ble._observeResume(charging);
        assert(ble._resumeGuard.state() == State::Stopping);
        assert(ble.wire.size() == 3);
    } else if (scenario == "stop-write-disconnect") {
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", "", [&] {
            ble.connected = false;
            ble._invalidateChargeRequestsOnDisconnect();
        });
        assert(has(ble.drain(), "stop-failed"));
        ble.connected = true;
        ble._chargeReconnected();
        nativeNow += 16000;
        ble._observeResume(charging);
        assert(ble.enqueueRequest("w_cha", "2"));
        assert(has(ble.drain(), "stop-failed"));
        assert(ble.wire.size() == 2);
    } else if (scenario == "zentri-stop-idle-start") {
        ble._isZentri = true;
        ble._chgProject = "";
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("w_cha", "2", ack);
        assert(has(ble.drain(), "stopping"));
        ble._observeResume("{\"r\":{\"st\":4,\"cp\":0}}");
        ble._observeResume("{\"r\":{\"st\":4,\"cp\":0}}");
        assert(ble._resumeGuard.state() == State::Stopping);
        ble._observeResume("{\"r\":{\"st\":2,\"cp\":0}}");
        ble._observeResume("{\"r\":{\"st\":2,\"cp\":0}}");
        assert(ble._resumeGuard.state() == State::Idle);
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("w_cha", "1", ack);
        assert(has(ble.drain(), "\"r\""));
        assert(ble.wire.size() == 2);
    } else if (scenario == "zentri-stop-during-start") {
        ble._isZentri = true;
        ble._chgProject = "";
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("w_cha", "1", ack, [&] {
            assert(ble.enqueueRequest("w_cha", "2"));
        });
        ble.drain();
        assert(ble._resumeGuard.stopPending());
        assert(has(ble.drain(), "legacy start outcome"));
        assert(ble._resumeGuard.state() == State::StopFailed);
        assert(ble.wire.size() == 1);
    } else if (scenario == "max-plus-start-stop-start") {
        for (bool plus : {false, true}) {
            WallboxBLE b;
            b.plus = plus;
            assert(b.enqueueRequest("w_cha", "1"));
            b.expect("r_dat", "null", paused);
            b.expect("w_cha", "1", ack);
            b.drain();
            b._observeResume(charging);
            assert(b.enqueueRequest("w_cha", plus ? "0" : "2"));
            b.expect("r_dat", "null", charging);
            b.expect("w_cha", plus ? "0" : "2", ack);
            assert(has(b.drain(), "stopping"));
            b._observeResume(paused);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Idle);
            assert(b.enqueueRequest("w_cha", "1"));
            b.expect("r_dat", "null", paused);
            b.expect("w_cha", "1", ack);
            b.drain();
            assert(b.wire.size() == 6);
        }
    } else if (scenario == "policy-power-boost" || scenario == "policy-schedule" ||
               scenario == "policy-solar") {
        const char* policyStatus = scenario == "policy-power-boost"
            ? "{\"r\":{\"st\":10,\"cp\":0}}"
            : scenario == "policy-schedule" ? "{\"r\":{\"st\":3,\"cp\":0}}"
            : "{\"r\":{\"st\":18,\"cp\":0}}";
        WallboxBLE& b = wallboxBLE;
        b.paused = true;
        const auto p = wb_cmd::buildCommand("start", "", "", "", "");
        assert(p.met == "s_cmode");
        assert(b.enqueueRequest(p.met.c_str(), p.par.c_str()));
        b.expect("r_dat", "null", policyStatus);
        b.expect("s_cmode", "{\"mode\":0}", ack);
        const String result = b.drain();
        assert(has(result, "\"accepted\"") && has(result, "\"unconfirmed\""));
        for (int poll = 0; poll < 2; ++poll) {
            nativeNow += 30000;
            b._observeResume(policyStatus);
            b._observeResumePolicy(automatic);
        }
        assert(b._resumeGuard.state() == State::PolicyWaiting);
        assert(has(b._resumeGuard.reply(), "\"policy\":\"confirmed\""));
        assert(has(b._resumeGuard.reply(), "\"charging\":\"pending\""));
        assert(!has(b._resumeGuard.reply(), "\"error\""));
        // Legitimate policy waits can last hours, and neither a stale true nor
        // a cleared false cache may turn a duplicate ON into a toggle.
        nativeNow += 6 * 60 * 60 * 1000;
        b._resumeGuard.tick(nativeNow);
        for (bool staleOverride : {true, false}) {
            b.paused = staleOverride;
            const auto again = wb_cmd::buildCommand("start", "", "", "", "");
            assert(b.enqueueRequest(again.met.c_str(), again.par.c_str()));
            assert(has(b.drain(), "interlocked"));
            b._observeResume(policyStatus);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
        }
        assert(b.wire.size() == 2);
        // Power Boost/schedule/solar approval, not a gateway fallback, starts it.
        b._observeResume(charging);
        assert(b._resumeGuard.state() == State::Charging);
        assert(has(b._resumeGuard.reply(), "\"policy\":\"confirmed\""));
        if (scenario == "policy-solar") {
            b._observeResume(paused);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            assert(b.enqueueRequest("w_cha", "1"));
            assert(has(b.drain(), "interlocked"));
        }
        assert(b.enqueueRequest("w_cha", "2"));
        // Policy can pause again before the STOP preflight, even though the
        // interlock last observed Charging. Do not lose that STOP intent.
        b.expect("r_dat", "null", policyStatus);
        b.drain();
        assert(b._resumeGuard.state() == State::StopPending);
        b.expect("r_dat", "null", waiting);
        b.expect("w_cha", "2", ack);
        b._observeResume(waiting);
        assert(b._resumeGuard.state() == State::Stopping);
        assert(b.expected.empty());
    } else if (scenario == "policy-stale-cache") {
        // A pre-command automatic reading and changes to the cached override
        // flag are not post-ACK policy confirmation.
        ble._observeResumePolicy(automatic);
        startResume(ble);
        ble.paused = false;
        ble._observeResumePolicy(automatic);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Pending);
        assert(ble.enqueueRequest("w_cha", "1"));
        assert(has(ble.drain(), "interlocked"));
        ble._observeResumePolicy(overridden);  // Explicit fresh contradiction.
        ble._observeResumePolicy(automatic);
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        ble._resumeGuard.tick(nativeNow);
        assert(ble._resumeGuard.state() == State::Unresolved);
        // Late evidence resolves the *policy* outcome without requiring power.
        ble._observeResumePolicy(automatic);
        assert(ble._resumeGuard.state() == State::PolicyWaiting);
        ble._observeResumePolicy("");
        assert(ble._resumeGuard.state() == State::PolicyWaiting);
        ble._observeResumePolicy(overridden);
        assert(ble._resumeGuard.state() == State::Unresolved);
        assert(ble._resumeGuard.blocksStart());
    } else if (scenario == "resume-preflight-st2") {
        WallboxBLE& b = wallboxBLE;
        b.paused = true;
        const auto p = wb_cmd::buildCommand("resume", "", "", "", "");
        assert(p.met == "s_cmode");
        assert(b.enqueueRequest(p.met.c_str(), p.par.c_str()));
        b.expect("r_dat", "null", waiting);
        b.expect("s_cmode", "{\"mode\":0}", ack);
        assert(has(b.drain(), "\"accepted\""));
        b._observeResumePolicy(overridden);
        assert(b._resumeGuard.state() == State::Pending);
        b._observeResumePolicy(automatic);
        b._observeResumePolicy(automatic);
        assert(b._resumeGuard.state() == State::PolicyWaiting);
        assert(b.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(b.drain(), "interlocked"));
        assert(b.wire.size() == 2);  // Read + actual policy write, never w_cha.
        for (const char* failure : {"", "{\"error\":{\"code\":6}}"}) {
            WallboxBLE rejected;
            rejected.paused = true;
            assert(rejected.enqueueRequest("s_cmode", "{\"mode\":0}"));
            rejected.expect("r_dat", "null", waiting);
            rejected.expect("s_cmode", "{\"mode\":0}", failure);
            const String reply = rejected.drain();
            assert(has(reply, "\"error\"") && !has(reply, "\"accepted\""));
            rejected._observeResumePolicy(automatic);
            rejected._observeResumePolicy(automatic);
            assert(rejected._resumeGuard.state() == State::Failed);
            assert(rejected.wire.size() == 2);
        }
        WallboxBLE unreadable;
        assert(unreadable.enqueueRequest("s_cmode", "{\"mode\":0}"));
        unreadable.expect("r_dat", "null", "{\"r\":{\"st\":2,\"cp\":null}}");
        const String notSent = unreadable.drain();
        assert(has(notSent, "\"error\"") && !has(notSent, "\"accepted\""));
        assert(unreadable.wire.size() == 1);
        WallboxBLE active;
        assert(active.enqueueRequest("s_cmode", "{\"mode\":0}"));
        active.expect("r_dat", "null", "{\"r\":{\"st\":2,\"cp\":0.5}}");
        const String alreadyCharging = active.drain();
        assert(has(alreadyCharging, "\"charging\":\"confirmed\""));
        assert(has(alreadyCharging, "\"policy\":\"unconfirmed\""));
        assert(!has(alreadyCharging, "\"accepted\"") && active.wire.size() == 1);
    } else if (scenario == "policy-stop-transitions") {
        for (int samples : {0, 1, 2}) {
            WallboxBLE b;
            startResume(b);
            for (int sample = 0; sample < samples; ++sample)
                b._observeResumePolicy(automatic);
            assert(b.enqueueRequest("w_cha", "2"));
            // Policy proof arriving before STOP executes cannot lose its intent.
            b._observeResumePolicy(automatic);
            b._observeResumePolicy(automatic);
            b.expect("r_dat", "null", paused);
            b.drain();
            assert(b._resumeGuard.state() == State::StopPending);
            b._observeResumePolicy(automatic);
            b._observeResumePolicy(automatic);
            assert(b._resumeGuard.state() == State::StopPending);
            assert(b.enqueueRequest("w_cha", "1"));
            assert(has(b.drain(), "interlocked"));
            b.expect("r_dat", "null", waiting);
            b.expect("w_cha", "2", ack);
            b._observeResume(waiting);
            assert(b._resumeGuard.state() == State::Stopping);
            b._observeResume(paused);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::RecoveryRequired);
            assert(b.expected.empty());
        }
        startResume(ble);
        ble._observeResumePolicy(automatic);
        ble._observeResumePolicy(automatic);
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", paused);
        ble.drain();
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        ble._resumeGuard.tick(nativeNow);
        assert(ble._resumeGuard.state() == State::StopUnresolved);
        recover(ble);
        ble._observeResumePolicy(automatic);  // Policy reads cannot complete recovery.
        assert(ble._resumeGuard.state() == State::Reconciling);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Idle);
    } else if (scenario == "policy-validation") {
        startResume(ble);
        for (const char* invalid : {
                "", "{", "[]", "{}", "{\"r\":null}", "{\"r\":[]}", "{\"r\":{}}",
                "{\"r\":{\"control_mode\":null}}", "{\"r\":{\"control_mode\":false}}",
                "{\"r\":{\"control_mode\":\"0\"}}", "{\"r\":{\"control_mode\":0.0}}",
                "{\"r\":{\"control_mode\":-1}}", "{\"r\":{\"control_mode\":2}}",
                "{\"error\":{\"code\":6},\"r\":{\"control_mode\":0}}",
                "{\"error\":false,\"r\":{\"control_mode\":0}}"}) {
            ble._observeResumePolicy(automatic);
            ble._observeResumePolicy(invalid);
            ble._observeResumePolicy(automatic);
            assert(ble._resumeGuard.state() == State::Pending);
            ble._observeResumePolicy(overridden);
        }
        ble._observeResumePolicy("{\"error\":null,\"r\":{\"control_mode\":0}}");
        ble._observeResumePolicy(automatic);
        assert(ble._resumeGuard.state() == State::PolicyWaiting);
    } else if (scenario == "policy-confirmed-while-charging") {
        ble._mqttPubEnabled = true;
        startResume(ble);
        ble._observeResume(charging);
        assert(ble.publications.size() == 1);
        assert(has(ble.publications.back(), "\"policy\":\"unconfirmed\""));
        ble._observeResumePolicy(automatic);
        ble._observeResumePolicy(automatic);
        assert(ble._resumeGuard.state() == State::Charging);
        assert(ble.publications.size() == 2);  // Policy-only change is observable.
        assert(has(ble.publications.back(), "\"policy\":\"confirmed\""));
    } else if (scenario == "normal-start-policy-isolation") {
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack);
        ble.drain();
        ble._observeResumePolicy(automatic);
        ble._observeResumePolicy(automatic);
        nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
        ble._resumeGuard.tick(nativeNow);
        assert(ble._resumeGuard.state() == State::Unresolved);
    } else if (scenario == "m3-f09-verified-external-stop") {
        // Commissioned 2026-12-02 (gateway e328961, WB1041051 fw 6.14.7,
        // Power Boost on, locked): START 23 verified by power, STOP via the
        // official app, paused 4/4 at zero power, then START 24 was refused
        // until cmd/recover_resume. Status, power and policy arrive on
        // independent polls, so cover each order of the override reading.
        wallboxBLE.paused = true;  // Locked: the planner sends s_cmode.
        const auto p = wb_cmd::buildCommand("start", "", "", "", "");
        assert(p.met == "s_cmode" && p.par == "{\"mode\":0}");
        for (int settledBeforeOverride : {2, 0, 1}) {
            WallboxBLE b;
            verifiedLockedStart(b);
            b._observeResume(decaying);  // Power still decaying: not settled.
            assert(b._resumeGuard.state() == State::Charging);
            for (int i = 0; i < settledBeforeOverride; ++i) b._observeResume(paused);
            b._observeResumePolicy(overridden);  // App STOP leaves control_mode=1.
            for (int i = settledBeforeOverride; i < 2; ++i) b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Idle);
            assert(!b._resumeGuard.blocksStart() && !b._resumeGuard.recoveryRequired());
            assert(b.wire.size() == 2);  // Nothing was sent automatically.
            nativeNow += 6 * 60 * 60 * 1000;
            b._resumeGuard.tick(nativeNow);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Idle && b.wire.size() == 2);
            // START 24: explicit, still locked, same session; no unlock needed.
            localResumeAccepted(b);
            assert(b.wire.size() == 4);
            // STOP 27 / START 28 / STOP 29: existing local cycles still work.
            for (int cycle = 0; cycle < 2; ++cycle) {
                nativeNow += 5 * 60 * 1000;  // Requests 26-29 were minutes apart.
                b._observeResumePolicy(automatic);
                b._observeResumePolicy(automatic);
                b._observeResume(charging);
                assert(b._resumeGuard.state() == State::Charging);
                assert(b.enqueueRequest("w_cha", "2"));
                b.expect("r_dat", "null", charging);
                b.expect("w_cha", "2", ack);
                b.drain();
                assert(b._resumeGuard.state() == State::Stopping);
                b._observeResume(paused);
                b._observeResume(paused);
                assert(b._resumeGuard.state() == State::Idle);
                if (cycle == 0) localResumeAccepted(b);
            }
            assert(b.expected.empty());
        }
    } else if (scenario == "m3-f09-unsettled-stop") {
        // Verified charging, external STOP, but stopped-state evidence never
        // settles before the override reading: positive admission stays blocked.
        verifiedLockedStart(ble);
        ble._observeResume(decaying);
        ble._observeResume(waiting);
        ble._observeResumePolicy(overridden);
        ble._observeResume(decaying);
        assert(ble._resumeGuard.state() == State::Charging);
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.wire.size() == 2);
        // Settled, then a later unsettled or unreadable sample before the
        // override: the override alone cannot resolve it; fresh settled
        // samples must follow.
        for (const char* unsettled : {waiting, decaying, "{}"}) {
            WallboxBLE b;
            verifiedLockedStart(b);
            b._observeResume(paused);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            b._observeResume(unsettled);
            b._observeResumePolicy(overridden);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            assert(has(b._resumeGuard.reply(), "\"policy\":\"unconfirmed\""));
            assert(b.enqueueRequest("s_cmode", "{\"mode\":0}"));
            assert(has(b.drain(), "interlocked"));
            nativeNow += 6 * 60 * 60 * 1000;  // Time alone never resolves it.
            b._resumeGuard.tick(nativeNow);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Idle);
            assert(b.wire.size() == 2);
        }
        // Policy (Power Boost/solar) pausing a verified session under
        // control_mode=0 keeps the existing wait; only an override resolves it.
        WallboxBLE policy;
        verifiedLockedStart(policy);
        policy._observeResume(paused);
        policy._observeResume(paused);
        policy._observeResumePolicy(automatic);
        policy._observeResume(paused);
        assert(policy._resumeGuard.state() == State::PolicyWaiting);
        assert(policy.enqueueRequest("w_cha", "1"));
        assert(has(policy.drain(), "interlocked"));
    } else if (scenario == "m3-f09-failed-poll") {
        // A failed, unreadable or suppressed poll between settled readings and
        // the override reading invalidates the settled evidence.
        const char* error = "{\"error\":{\"code\":6}}";
        for (int kind = 0; kind < 4; ++kind) {
            WallboxBLE b;
            verifiedLockedStart(b);
            b._cachedStatusJson = charging;
            statusPoll(b, {paused, paused});  // Charging -> stopped, confirmed.
            statusPoll(b, {paused});
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            if (kind == 0) statusPoll(b, {"", ""});        // Read and retry fail.
            if (kind == 1) statusPoll(b, {"", "{}"});      // Retry unreadable.
            if (kind == 2) statusPoll(b, {error});         // Error reply.
            if (kind == 3) {                               // Suppressed blip.
                b._cachedStatusJson = charging;
                statusPoll(b, {paused, ""});
            }
            b._observeResumePolicy(overridden);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            assert(b.enqueueRequest("s_cmode", "{\"mode\":0}"));
            assert(has(b.drain(), "interlocked"));
            // Two new settled polls are required; one is not enough.
            b._cachedStatusJson = paused;
            statusPoll(b, {paused});
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            statusPoll(b, {paused});
            assert(b._resumeGuard.state() == State::Idle);
        }
        // An acknowledged STOP also needs two settled readings in a row,
        // including when the link drops during the failed read.
        for (bool linkLost : {false, true}) {
            WallboxBLE b;
            verifiedLockedStart(b);
            assert(b.enqueueRequest("w_cha", "2"));
            b.expect("r_dat", "null", charging);
            b.expect("w_cha", "2", ack);
            b.drain();
            statusPoll(b, {paused});
            if (linkLost) {
                b.expect("r_dat", "null", "", [&] { b.connected = false; });
                assert(b._readPolledStatus().status.isEmpty());
                b.connected = true;
            } else {
                statusPoll(b, {"", ""});
            }
            statusPoll(b, {paused});
            assert(b._resumeGuard.state() == State::Stopping);
            statusPoll(b, {paused});
            assert(b._resumeGuard.state() == State::Idle);
        }
        // A failed poll releases nothing and discards no STOP intent.
        WallboxBLE pending;
        startResume(pending);
        statusPoll(pending, {"", ""});
        assert(pending._resumeGuard.state() == State::Pending);
        assert(pending.enqueueRequest("w_cha", "2"));
        pending.expect("r_dat", "null", paused);
        pending.drain();
        assert(pending._resumeGuard.stopPending());
        const size_t sent = pending.wire.size();
        statusPoll(pending, {"", ""});
        assert(pending._resumeGuard.stopPending());
        assert(pending.wire.size() == sent + 2);  // The two reads only.
        assert(pending.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(pending.drain(), "interlocked"));
        WallboxBLE unsent;
        startResume(unsent);
        assert(unsent.enqueueRequest("w_cha", "2"));
        unsent.expect("r_dat", "null", "");
        unsent.drain();
        assert(unsent._resumeGuard.state() == State::StopUnsent);
        statusPoll(unsent, {"", ""});
        assert(unsent._resumeGuard.state() == State::StopUnsent);
    } else if (scenario == "m3-f09-disconnect-evidence") {
        // Settled samples collected before a BLE disconnect are not consecutive
        // with samples from the new link. Verification itself is kept.
        for (int before : {1, 2}) {
            WallboxBLE b;
            verifiedLockedStart(b);
            for (int i = 0; i < before; ++i) b._observeResume(paused);
            const State held = b._resumeGuard.state();
            dropAndReconnect(b);
            assert(b._resumeGuard.state() == held);  // Not reset to idle.
            b._observeResumePolicy(overridden);
            assert(b._resumeGuard.state() == held);
            assert(b.enqueueRequest("s_cmode", "{\"mode\":0}"));
            assert(has(b.drain(), "interlocked"));
            b._observeResume(paused);
            assert(b._resumeGuard.state() == held);  // One fresh sample.
            b._observeResume(paused);
            // Resolved by two fresh samples, so verification survived.
            assert(b._resumeGuard.state() == State::Idle);
            assert(b.wire.size() == 2);
        }
        // An acknowledged STOP, with and without the delayed-START latch.
        for (bool verified : {true, false}) {
            WallboxBLE b;
            if (verified) verifiedLockedStart(b);
            else startResume(b);
            assert(b.enqueueRequest("w_cha", "2"));
            b.expect("r_dat", "null", charging);
            b.expect("w_cha", "2", ack);
            b.drain();
            assert(b._resumeGuard.recoveryRequired() == !verified);
            b._observeResume(paused);
            dropAndReconnect(b);
            assert(b._resumeGuard.state() == State::Stopping);
            assert(b._resumeGuard.recoveryRequired() == !verified);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Stopping);
            b._observeResume(paused);
            assert(b._resumeGuard.state() ==
                   (verified ? State::Idle : State::RecoveryRequired));
            assert(b._resumeGuard.recoveryRequired() == !verified);
        }
        // Unresolved START protection and STOP intent are kept.
        WallboxBLE start;
        startResume(start);
        dropAndReconnect(start);
        assert(start._resumeGuard.state() == State::Pending);
        assert(start.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(start.drain(), "interlocked"));
        assert(start.enqueueRequest("w_cha", "2"));
        start.expect("r_dat", "null", paused);
        start.drain();
        assert(start._resumeGuard.state() == State::StopPending);
        dropAndReconnect(start);
        assert(start._resumeGuard.state() == State::StopPending);
        assert(start._resumeGuard.recoveryRequired());
        WallboxBLE unsent;
        startResume(unsent);
        assert(unsent.enqueueRequest("w_cha", "2"));
        unsent.expect("r_dat", "null", "");
        unsent.drain();
        assert(unsent._resumeGuard.state() == State::StopUnsent);
        dropAndReconnect(unsent);  // Existing reconnect handling re-arms it.
        assert(unsent._resumeGuard.state() == State::StopPending);
        assert(unsent._resumeGuard.recoveryRequired());
        // A reconciliation cannot be completed from the new link.
        WallboxBLE reconciling;
        startResume(reconciling, "");
        recover(reconciling);
        dropAndReconnect(reconciling);
        reconciling._observeResume(paused);
        assert(reconciling._resumeGuard.state() == State::Failed);
        reconciling._observeResume(paused);
        assert(reconciling._resumeGuard.state() == State::Failed);
    } else if (scenario == "m3-f09-unverified-start") {
        // START dispatched, policy confirmed, never physically verified:
        // settled/duplicate/stale observations keep the unresolved protection.
        ble._observeResume(charging);  // Before the START: not its evidence.
        startResume(ble);
        ble._observeResumePolicy(automatic);
        ble._observeResumePolicy(automatic);
        assert(ble._resumeGuard.state() == State::PolicyWaiting);
        for (const char* status : {paused, paused, waiting, decaying, paused, paused, "{}"}) {
            ble._observeResume(status);
            ble._observeResumePolicy(automatic);
            assert(ble._resumeGuard.state() == State::PolicyWaiting);
        }
        ble._observeResumePolicy(overridden);
        assert(ble._resumeGuard.state() == State::Unresolved);
        for (int poll = 0; poll < 3; ++poll) ble._observeResume(paused);
        nativeNow += 6 * 60 * 60 * 1000;
        ble._resumeGuard.tick(nativeNow);
        assert(ble._resumeGuard.state() == State::Unresolved);
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.wire.size() == 2);
        // Explicit operator recovery is still required and unchanged.
        recover(ble);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::Idle);
        // A verified earlier lifecycle does not carry over to a later START.
        WallboxBLE b;
        verifiedLockedStart(b);
        b._observeResume(paused);
        b._observeResume(paused);
        b._observeResumePolicy(overridden);
        assert(b._resumeGuard.state() == State::Idle);
        localResumeAccepted(b);
        b._observeResumePolicy(automatic);
        b._observeResumePolicy(automatic);
        b._observeResume(paused);
        b._observeResume(paused);
        b._observeResumePolicy(overridden);
        assert(b._resumeGuard.state() == State::Unresolved);
        // Recovery is still rejected when the guard is not unresolved.
        WallboxBLE idle;
        verifiedLockedStart(idle);
        idle._observeResume(paused);
        idle._observeResume(paused);
        idle._observeResumePolicy(overridden);
        assert(idle.enqueueRequest("gw_reconcile", "\"confirmed\""));
        idle.expect("r_dat", "null", paused);
        assert(has(idle.drain(), "reconciliation requires"));
        assert(idle._resumeGuard.state() == State::Idle);
    } else if (scenario == "m3-f09-disconnect-ambiguous-start") {
        // BLE loss during an ambiguous START cannot resolve it on reconnect.
        for (bool policyBeforeDisconnect : {true, false}) {
            WallboxBLE b;
            startResume(b);
            if (policyBeforeDisconnect) {
                b._observeResumePolicy(automatic);
                b._observeResumePolicy(automatic);
            }
            b.connected = false;
            b._invalidateChargeRequestsOnDisconnect();
            assert(!b.enqueueRequest("s_cmode", "{\"mode\":0}"));
            b._observeResume(paused);
            b.connected = true;
            b._chargeLinkInvalidated = false;
            b._chargeReconnected();
            b._observeResumePolicy(automatic);
            b._observeResume(paused);
            b._observeResumePolicy(automatic);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::PolicyWaiting);
            b._observeResumePolicy(overridden);
            assert(b._resumeGuard.state() == State::Unresolved);
            assert(b.enqueueRequest("s_cmode", "{\"mode\":0}"));
            assert(has(b.drain(), "interlocked"));
            assert(b.wire.size() == 2);
        }
    } else if (scenario == "m3-f09-stop-priority") {
        // After resolution, STOP still wins over a queued positive command.
        verifiedLockedStart(ble);
        ble._observeResume(paused);
        ble._observeResume(paused);
        ble._observeResumePolicy(overridden);
        assert(ble._resumeGuard.state() == State::Idle);
        assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", paused);
        assert(has(ble.drain(), "not-charging"));
        assert(has(ble.drain(), "cancelled"));
        assert(ble.wire.size() == 3);  // Only the STOP's fresh read.
        // A STOP executed while waiting keeps its intent; a later override
        // reading cannot discard it or re-admit positive commands.
        WallboxBLE b;
        verifiedLockedStart(b);
        b._observeResume(paused);
        b._observeResume(paused);
        assert(b.enqueueRequest("w_cha", "2"));
        b.expect("r_dat", "null", paused);
        b.drain();
        assert(b._resumeGuard.state() == State::StopPending);
        b._observeResumePolicy(overridden);
        assert(b._resumeGuard.state() == State::StopPending);
        assert(b.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(has(b.drain(), "interlocked"));
        // A STOP admitted before the override reading still runs first.
        WallboxBLE c;
        verifiedLockedStart(c);
        c._observeResume(paused);
        c._observeResume(paused);
        assert(c.enqueueRequest("s_cmode", "{\"mode\":0}"));
        assert(c.enqueueRequest("w_cha", "2"));
        c._observeResumePolicy(overridden);
        assert(c._resumeGuard.state() == State::Idle);
        c.expect("r_dat", "null", paused);
        assert(has(c.drain(), "not-charging"));
        assert(has(c.drain(), "cancelled"));
        assert(c.wire.size() == 3 && c.expected.empty());
    } else if (scenario == "skipped-stop-incident-replay") {
        // Production, 6 Dec 2026: STOP while Power Boost queued the new session.
        for (int publication = 0; publication < 2; ++publication) {  // HA repeats it.
            assert(ble.enqueueRequest("w_cha", "2"));
            ble.expect("r_dat", "null", queued);
            assert(has(ble.drain(), "not-charging"));
            assert(ble._resumeGuard.state() == State::Idle);
            nativeNow += 60000;
        }
        ble._observeResume(lockedIdle);  // The queued session cleared after LOCK.
        assert(ble._resumeGuard.state() == State::Idle);
        assert(ble._positiveInterlock() == nullptr);
        assert(ble.wire.size() == 2 && ble.expected.empty());  // Reads only.
    } else if (scenario == "skipped-stop-locked-idle") {
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", lockedIdle);
        assert(has(ble.drain(), "not-charging"));
        assert(ble._resumeGuard.state() == State::Idle);
        assert(ble._positiveInterlock() == nullptr);
        assert(ble.wire.size() == 1 && ble.expected.empty());
    } else if (scenario == "skipped-stop-then-charging") {
        // From an idle guard and from a verified charge that Power Boost queued.
        for (bool afterCharge : {false, true}) {
            WallboxBLE b;
            if (afterCharge) {
                assert(b.enqueueRequest("w_cha", "1"));
                b.expect("r_dat", "null", paused);
                b.expect("w_cha", "1", ack);
                b.drain();
                b._observeResume(charging);
                assert(b._resumeGuard.state() == State::Charging);
            }
            const State before = b._resumeGuard.state();
            assert(b.enqueueRequest("w_cha", "2"));
            b.expect("r_dat", "null", queued);
            assert(has(b.drain(), "not-charging"));
            assert(b._resumeGuard.state() == before);
            const auto writes = b.wire.size();
            b._observeResume(charging);  // The gateway holds no STOP intent.
            assert(b.wire.size() == writes);
            assert(b.enqueueRequest("w_cha", "2"));  // The controller repeats it.
            b.expect("r_dat", "null", charging);
            b.expect("w_cha", "2", ack);
            assert(has(b.drain(), "stopping"));
            assert(b.wire.size() == writes + 2 && b.expected.empty());
            b._observeResume(paused);
            b._observeResume(paused);
            assert(b._resumeGuard.state() == State::Idle);
        }
    } else if (scenario == "skipped-stop-then-lost-ack") {
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", queued);
        ble.drain();
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", charging);
        ble.expect("w_cha", "2", "");
        assert(has(ble.drain(), "stop-failed"));
        nativeNow += 16000;
        assert(ble.enqueueRequest("w_cha", "2"));
        assert(has(ble.drain(), "stop-failed"));
        assert(ble.enqueueRequest("w_cha", "1"));
        assert(has(ble.drain(), "interlocked"));
        assert(ble.wire.size() == 3 && ble.expected.empty());  // No second toggle.
    } else if (scenario == "queued-stop-after-committed-start") {
        // A START may still execute: the STOP intent and the latch both stay.
        assert(ble.enqueueRequest("w_cha", "1"));
        ble.expect("r_dat", "null", paused);
        ble.expect("w_cha", "1", ack);
        ble.drain();
        assert(ble.enqueueRequest("w_cha", "2"));
        ble.expect("r_dat", "null", queued);
        ble.drain();
        ble._observeResume(lockedIdle);
        ble._observeResume(lockedIdle);
        assert(ble._resumeGuard.state() == State::StopPending);
        assert(ble._resumeGuard.recoveryRequired());
        ble.expect("r_dat", "null", waiting);
        ble.expect("w_cha", "2", ack);
        ble._observeResume(waiting);
        assert(ble._resumeGuard.state() == State::Stopping);
        ble._observeResume(paused);
        ble._observeResume(paused);
        assert(ble._resumeGuard.state() == State::RecoveryRequired);
        assert(ble.expected.empty());
    } else {
        return 2;
    }
    return 0;
}
