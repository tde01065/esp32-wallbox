// Offline tests of the desired-state contract v2 (wb_desired) and of the real
// executor glue (wb_charge_control.cpp) against the native WallboxBLE shim.
// Charger replies are SIMULATED from the verified semantics in
// docs/desired-state-contract.md; passing does not prove charger behaviour.
#include "wb_ble.h"
#include "wb_charging_command.h"
#include "wb_cmd.h"
#include "wb_desired.h"
#include "wb_log.h"
#include "wb_session_observation.h"

#include <ArduinoJson.h>
#include <cassert>
#include <cfloat>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

WallboxBLE wallboxBLE;
NativeLog Log;
uint64_t nativeNow = 1000;

namespace {

using namespace wb_desired;
namespace obs = wb_session_observation;

const char* C1 = "c1c1c1c1c1c1c1c1";
const char* C2 = "c2c2c2c2c2c2c2c2";
const char* ack = "{\"r\":0}";

// ep: the adoption epoch the message carries ("" = field absent).
std::string head(const char* c, uint32_t seq, const std::string& ep) {
    return std::string("{\"v\":2,\"controller\":\"") + c + "\",\"seq\":" + std::to_string(seq) +
           (ep.empty() ? std::string() : ",\"adoption\":\"" + ep + "\"");
}
std::string deny(const char* c, uint32_t seq, const std::string& ep) {
    return head(c, seq, ep) + ",\"managed\":true,\"charging_allowed\":false}";
}
std::string allow(const char* c, uint32_t seq, const std::string& ep, int a = 16, int lease = 60) {
    return head(c, seq, ep) + ",\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":" +
           std::to_string(a) + ",\"lease_s\":" + std::to_string(lease) + "}";
}
std::string release(const char* c, uint32_t seq, const std::string& ep) {
    return head(c, seq, ep) + ",\"managed\":false}";
}

Message msgOf(const std::string& json) {
    Message m;
    assert(parse(json.c_str(), json.size(), 32, m));
    return m;
}

Outcome send(WallboxBLE& b, const std::string& json) {
    return b.applyDesired(msgOf(json));
}
// The epoch the gateway currently publishes (HA reads it from the observation).
std::string ep(const WallboxBLE& b) { return b._desired.adoption; }
std::string ep(const State& s) { return s.adoption; }

std::string st(int status, int cur = 16, const char* cp = "0") {
    return "{\"r\":{\"st\":" + std::to_string(status) + ",\"cp\":" + cp +
           ",\"cur\":" + std::to_string(cur) + "}}";
}
std::string lockReply(int lock, int chargerStatus = -1) {
    std::string s = "{\"r\":{\"lock_status\":" + std::to_string(lock);
    if (chargerStatus >= 0) s += ",\"charger_status\":" + std::to_string(chargerStatus);
    return s + "}}";
}

obs::Control control(WallboxBLE& b) {
    std::lock_guard<std::mutex> hold(b.cache);
    return b._desiredControl();
}
std::string execution(WallboxBLE& b) { return control(b).execution; }
std::string lastResult(WallboxBLE& b) {
    const char* r = control(b).lastActionResult;
    return r ? r : "null";
}
size_t writes(const WallboxBLE& b, const char* met) {
    size_t n = 0;
    for (const auto& w : b.wire) n += w.first == met;
    return n;
}

void managedMax(WallboxBLE& b, int lock) {
    b.setDesiredManaged(false);
    assert(send(b, deny(C1, 1, ep(b))).result == Result::Accepted);
    b._observeSessionLink();
    if (lock >= 0) b._observeSessionLock(lockReply(lock).c_str());
}

// ---------------- pure: parse / accept / permission ----------------

void parsing() {
    const std::string E = "0a1b2c3d";
    Message m;
    assert(parse(allow(C1, 1, E).c_str(), allow(C1, 1, E).size(), 32, m) && m.kind == Kind::Allow);
    assert(m.currentA == 16 && m.leaseS == 60 && m.seq == 1 && std::strcmp(m.controller, C1) == 0);
    assert(std::string(m.adoption) == E);
    assert(parse(deny(C1, 7, "").c_str(), deny(C1, 7, "").size(), 32, m) && m.kind == Kind::Deny);
    assert(!m.adoption[0]);   // absent adoption: parsed, then refused by accept()
    assert(parse(release(C1, 9, E).c_str(), release(C1, 9, E).size(), 32, m) && m.kind == Kind::Release);
    // Ceiling applies to current_limit_a only.
    assert(!parse(allow(C1, 1, E, 20).c_str(), allow(C1, 1, E, 20).size(), 16, m));
    assert(parse(allow(C1, 1, E, 16).c_str(), allow(C1, 1, E, 16).size(), 16, m));
    const char* bad[] = {
        "", "{", "[]", "null", "{}",
        "{\"v\":1,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":\"2\",\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"C1C1C1C1\",\"seq\":1,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c\",\"seq\":1,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1a\",\"seq\":1,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":0,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":2147483648,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1.5,\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":1,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"lease_s\":60}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":16}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":5,\"lease_s\":60}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":33,\"lease_s\":60}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":16,\"lease_s\":9}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":16,\"lease_s\":121}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"managed\":true,\"charging_allowed\":true,\"current_limit_a\":\"16\",\"lease_s\":60}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"adoption\":\"0A1B2C3D\",\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"adoption\":\"0a1b2c3\",\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"adoption\":\"0a1b2c3d4\",\"managed\":true,\"charging_allowed\":false}",
        "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":1,\"adoption\":12345678,\"managed\":true,\"charging_allowed\":false}",
    };
    for (const char* p : bad) {
        if (parse(p, std::strlen(p), 32, m) || m.kind != Kind::None) {
            std::fprintf(stderr, "accepted invalid payload: %s\n", p);
            assert(false);
        }
    }
    assert(!parse(nullptr, 0, 32, m));
    // Unknown keys are ignored; a release needs no permission fields.
    const char* extra = "{\"v\":2,\"controller\":\"c1c1c1c1\",\"seq\":3,\"managed\":false,\"x\":[1]}";
    assert(parse(extra, std::strlen(extra), 32, m) && m.kind == Kind::Release);
    // The response echoes the gateway epoch after the message.
    State s = boot(false, 0x0a1b2c3d);
    const Outcome invalid = accept(s, Message(), 0, 1);
    assert(responseJson(invalid, nullptr) ==
           "{\"result\":\"rejected\",\"reason\":\"invalid\",\"controller\":null,\"seq\":null,"
           "\"adoption\":\"0a1b2c3d\"}");
    const Outcome ok = accept(s, msgOf(deny(C1, 4, E)), 0, 0xffffffff);
    const Message d4 = msgOf(deny(C1, 4, E));
    assert(responseJson(ok, &d4) ==
           "{\"result\":\"accepted\",\"reason\":null,\"controller\":\"c1c1c1c1c1c1c1c1\",\"seq\":4,"
           "\"adoption\":\"ffffffff\"}");
}

void acceptance() {
    State s = boot(false, 1);
    assert(std::string(s.adoption) == "00000001");
    assert(!permission(s, 0).allowed && permission(s, 0).reason == DesiredReason::Unmanaged);
    // Allow without an adopted controller (fresh boot) is a mismatch.
    assert(accept(s, msgOf(allow(C1, 1, ep(s))), 0, 2).reason == Reason::ControllerMismatch);
    // A deny without/with a wrong epoch on an unmanaged gateway is a no-op.
    for (const char* wrong : {"", "deadbeef"}) {
        const Outcome o = accept(s, msgOf(deny(C1, 1, wrong)), 0, 2);
        assert(o.result == Result::Ignored && o.reason == Reason::AdoptionMismatch);
        assert(!s.managed && !s.controller[0] && s.seq == 0 && std::string(s.adoption) == "00000001");
    }
    // Adoption with the published epoch renews the epoch.
    const std::string e1 = ep(s);
    Outcome o = accept(s, msgOf(deny(C1, 1, e1)), 0, 2);
    assert(o.result == Result::Accepted && s.managed && std::strcmp(s.controller, C1) == 0 && s.seq == 1);
    assert(ep(s) == "00000002" && std::string(o.adoption) == "00000002");
    // The pre-adoption epoch no longer authorises anything.
    assert(accept(s, msgOf(allow(C1, 2, e1)), 0, 3).reason == Reason::AdoptionMismatch);
    assert(accept(s, msgOf(allow(C1, 2, "")), 0, 3).reason == Reason::AdoptionMismatch);
    assert(!permission(s, 0).allowed);
    assert(accept(s, msgOf(allow(C1, 2, ep(s))), 0, 3).result == Result::Accepted);
    assert(permission(s, 0).allowed && permission(s, 0).currentA == 16 && ep(s) == "00000002");
    // Duplicate and stale allow.
    o = accept(s, msgOf(allow(C1, 2, ep(s))), 0, 3);
    assert(o.result == Result::Ignored && o.reason == Reason::Stale && permission(s, 0).allowed);
    // A stale (redelivered) deny is ignored but still revokes.
    o = accept(s, msgOf(deny(C1, 1, ep(s))), 0, 3);
    assert(o.result == Result::Ignored && o.reason == Reason::Stale);
    assert(!permission(s, 0).allowed && permission(s, 0).reason == DesiredReason::Denied && s.seq == 2);
    assert(accept(s, msgOf(allow(C1, 3, ep(s))), 0, 3).result == Result::Accepted);
    // Foreign allow / release cannot restore or release.
    assert(accept(s, msgOf(allow(C2, 99, ep(s))), 0, 3).reason == Reason::ControllerMismatch);
    assert(accept(s, msgOf(release(C2, 99, ep(s))), 0, 3).reason == Reason::ControllerMismatch);
    assert(s.managed && std::strcmp(s.controller, C1) == 0 && s.seq == 3 && permission(s, 0).allowed);
    // A foreign deny with a wrong epoch revokes without adopting.
    o = accept(s, msgOf(deny(C2, 1, "deadbeef")), 0, 3);
    assert(o.result == Result::Ignored && o.reason == Reason::AdoptionMismatch);
    assert(std::strcmp(s.controller, C1) == 0 && s.seq == 3 && !permission(s, 0).allowed);
    assert(accept(s, msgOf(allow(C1, 4, ep(s))), 0, 3).result == Result::Accepted);
    // Release: pending (denied, still managed) until the gateway verifies it.
    assert(accept(s, msgOf(release(C1, 5, ep(s))), 0, 3).result == Result::Accepted);
    Permission p = permission(s, 0);
    assert(s.managed && s.releasing && !p.allowed && p.reason == DesiredReason::Releasing);
    assert(accept(s, msgOf(allow(C1, 4, ep(s))), 0, 3).reason == Reason::Stale);   // no undo
    assert(accept(s, msgOf(deny(C1, 3, ep(s))), 0, 3).reason == Reason::Stale);
    assert(s.releasing);
    // A current deny from the adopted controller cancels the release.
    assert(accept(s, msgOf(deny(C1, 6, ep(s))), 0, 3).result == Result::Accepted);
    assert(s.managed && !s.releasing && permission(s, 0).reason == DesiredReason::Denied);
    assert(accept(s, msgOf(release(C1, 7, ep(s))), 0, 3).result == Result::Accepted);
    const std::string old = ep(s);
    completeRelease(s, 9);
    p = permission(s, 0);
    assert(!s.managed && !s.controller[0] && s.seq == 0 && !s.releasing);
    assert(p.reason == DesiredReason::Released && ep(s) == "00000009");
    // Replays of the old pair after the release have no effect.
    assert(accept(s, msgOf(allow(C1, 8, old)), 0, 10).reason == Reason::ControllerMismatch);
    assert(accept(s, msgOf(release(C1, 8, old)), 0, 10).reason == Reason::ControllerMismatch);
    assert(accept(s, msgOf(deny(C1, 8, old)), 0, 10).reason == Reason::AdoptionMismatch);
    assert(!s.managed && !s.controller[0] && ep(s) == "00000009");
    // A new epoch never repeats the current one.
    completeRelease(s, 9);
    assert(ep(s) == "0000000a");
    // Persisted managed: boot denies with no controller and a fresh epoch.
    s = boot(true, 0x1234abcd);
    p = permission(s, 0);
    assert(!p.allowed && p.reason == DesiredReason::NoController && p.leaseRemainingMs == -1);
    assert(ep(s) == "1234abcd");
    assert(accept(s, msgOf(allow(C1, 1, ep(s))), 0, 2).reason == Reason::ControllerMismatch);
    assert(accept(s, msgOf(deny(C1, 1, "00000002")), 0, 2).reason == Reason::AdoptionMismatch);
    assert(s.managed && !s.controller[0]);
    assert(accept(s, msgOf(deny(C1, 1, ep(s))), 0, 2).result == Result::Accepted);
}

// F04 (review): A deny1, A allow2; B deny1 adopts B; delayed A deny1 and A
// allow2 must not restore permission.
void retiredController() {
    const char* A = C1;
    const char* B = C2;
    State s = boot(false, 0x10);
    const std::string e0 = ep(s);
    assert(accept(s, msgOf(deny(A, 1, e0)), 0, 0x11).result == Result::Accepted);
    const std::string e1 = ep(s);
    assert(accept(s, msgOf(allow(A, 2, e1)), 0, 0x12).result == Result::Accepted);
    assert(accept(s, msgOf(deny(B, 1, e1)), 0, 0x12).result == Result::Accepted);
    assert(std::strcmp(s.controller, B) == 0 && ep(s) == "00000012");
    assert(accept(s, msgOf(deny(A, 1, e0)), 0, 0x13).reason == Reason::AdoptionMismatch);
    assert(accept(s, msgOf(allow(A, 2, e1)), 0, 0x13).reason == Reason::ControllerMismatch);
    // Even a delayed A deny carrying the epoch it saw cannot adopt A back.
    assert(accept(s, msgOf(deny(A, 3, e1)), 0, 0x13).reason == Reason::AdoptionMismatch);
    assert(std::strcmp(s.controller, B) == 0 && s.seq == 1 && !permission(s, 0).allowed);
}

void lease() {
    // Lease counted from receipt, across the 32-bit millis() wrap.
    State s = boot(false, 1);
    const uint64_t t = 0xFFFFFFFFULL - 4000;
    accept(s, msgOf(deny(C1, 1, ep(s))), t, 2);
    const std::string expired = ep(s);
    accept(s, msgOf(allow(C1, 2, expired, 10, 10)), t, 3);
    Permission p = permission(s, t + 9999);
    assert(p.allowed && p.leaseRemainingMs == 1 && p.currentA == 10);
    p = permission(s, t + 10000);
    assert(!p.allowed && p.reason == DesiredReason::LeaseExpired && p.leaseRemainingMs == 0);
    assert(p.currentA == 0);
    // K3.3 counterexample: after expiry, a delayed newer ALLOW from the same
    // controller with the expired epoch arrives before any tick noticed the
    // expiry. It must not resurrect the permission: expiry ends the adoption.
    Outcome o = accept(s, msgOf(allow(C1, 3, expired, 10, 120)), t + 20000, 4);
    assert(o.result == Result::Rejected && o.reason == Reason::ControllerMismatch);
    assert(!s.controller[0] && s.seq == 0 && ep(s) != expired && std::string(o.adoption) == ep(s));
    p = permission(s, t + 20000);
    assert(!p.allowed && p.reason == DesiredReason::LeaseExpired && p.leaseRemainingMs == -1);
    assert(accept(s, msgOf(deny(C1, 4, expired)), t + 20000, 5).reason == Reason::AdoptionMismatch);
    assert(!expireLease(s, t + 30000, 6));                    // already ended, epoch kept
    // The live controller recovers through a fresh adoption with the new epoch.
    assert(accept(s, msgOf(deny(C1, 5, ep(s))), t + 21000, 6).result == Result::Accepted);
    assert(permission(s, t + 21000).reason == DesiredReason::Denied);
    assert(accept(s, msgOf(allow(C1, 6, ep(s), 10, 120)), t + 22000, 7).result == Result::Accepted);
    assert(permission(s, t + 141999).allowed);
    assert(accept(s, msgOf(allow(C1, 7, expired, 10, 120)), t + 23000, 8).reason == Reason::AdoptionMismatch);
    // The tick path expires exactly at the lease end, with a new epoch.
    const std::string live = ep(s);
    assert(!expireLease(s, t + 141999, 9) && ep(s) == live);
    assert(expireLease(s, t + 142000, 9) && ep(s) != live && !permission(s, t + 142000).allowed);
}

// ---------------- pure: decide ----------------

Observation fresh(int status, bool started = false, int lock = 0, int cur = 16) {
    Observation o;
    o.bleConnected = true;
    o.hasStatus = true;
    o.statusAtMs = 100000;
    o.status = status;
    o.started = started;
    o.hasCurrent = true;
    o.currentA = cur;
    o.lock = lock;
    return o;
}

Permission allowed(int a = 16) {
    Permission p;
    p.allowed = true;
    p.currentA = a;
    p.reason = DesiredReason::Allowed;
    return p;
}

void decisions() {
    const uint64_t now = 100000;
    const Permission no;
    Memory m;
    // Deny.
    assert(decide(false, no, fresh(1, true), m, now).execution == Execution::Unmanaged);
    assert(decide(false, no, fresh(1, true), m, now).action == Action::None);
    assert(decide(true, no, fresh(1, true), m, now).action == Action::Stop);
    assert(decide(true, no, fresh(4, false, 1), m, now).action == Action::None);
    assert(decide(true, no, fresh(4, false, 0), m, now).action == Action::Lock);   // never a toggle on st 4
    assert(decide(true, no, fresh(4, false, -1), m, now).action == Action::Lock);
    for (int q : {3, 10}) {
        assert(decide(true, no, fresh(q, false, 0), m, now).action == Action::Lock);
        const Decision d = decide(true, no, fresh(q, false, 1), m, now);
        assert(d.action == Action::None && d.execution == Execution::CannotStopQueued);
    }
    for (int lock : {-1, 0, 1}) {   // st 6: locked, plugged or not: idle, never a fault
        const Decision d = decide(true, no, fresh(6, false, lock), m, now);
        assert(d.action == Action::None && d.execution == Execution::Idle);
    }
    assert(decide(true, no, fresh(0, false, 1), m, now).execution == Execution::Idle);
    // Deny without BLE / with stale status.
    Observation down = fresh(1, true);
    down.bleConnected = false;
    assert(decide(true, no, down, m, now).execution == Execution::BleDisconnected);
    assert(decide(true, no, down, m, now).action == Action::None);
    Observation stale = fresh(1, true, 1);
    stale.statusAtMs = now - kMaxStatusAgeMs - 1;
    assert(decide(true, no, stale, m, now).execution == Execution::StatusStale);
    stale.lock = 0;
    assert(decide(true, no, stale, m, now).action == Action::Lock);   // negative needs no fresh r_dat

    // Repeated STOP (O01): only on a started sample taken after the settle window.
    Memory sm;
    recordWrite(sm, Action::Stop, 0, now);
    Observation still = fresh(1, true, 1);
    still.statusAtMs = now + 10000;
    observe(sm, still);
    Decision d = decide(true, no, still, sm, now + 10000);
    assert(d.action == Action::None && d.execution == Execution::StopUnconfirmed);
    still.lock = 0;   // stop pending, unlocked: lock is allowed meanwhile
    assert(decide(true, no, still, sm, now + 10000).action == Action::Lock);
    still.lock = 1;
    Observation before = still;
    before.statusAtMs = now - 1;   // a sample from before the write never counts
    observe(sm, before);
    assert(sm.stopValid);
    for (uint64_t at : {15000ULL, 40000ULL, kToggleSettleMs - 1ULL}) {   // a late STOP may still pause
        still.statusAtMs = now + at;
        observe(sm, still);
        d = decide(true, no, still, sm, now + at);
        assert(sm.stopValid && d.action == Action::None && d.execution == Execution::StopUnconfirmed);
    }
    still.statusAtMs = now + kToggleSettleMs;
    observe(sm, still);
    assert(!sm.stopValid && decide(true, no, still, sm, now + kToggleSettleMs).action == Action::Stop);
    Memory stopped;
    recordWrite(stopped, Action::Stop, 0, now);
    Observation paused = fresh(4, false, 1);
    paused.statusAtMs = now + 1;
    observe(stopped, paused);
    assert(!stopped.stopValid && decide(true, no, paused, stopped, now + 1).execution == Execution::Idle);
    // Deny after a START write: not idle (a release cannot complete) until a
    // not-started sample after the settle window.
    Memory started;
    recordWrite(started, Action::Start, 0, now);
    Observation quiet = fresh(4, false, 1);
    quiet.statusAtMs = now + 60000;
    d = decide(true, no, quiet, started, now + 60000);
    assert(d.action == Action::None && d.execution == Execution::StartUnconfirmed);
    quiet.statusAtMs = now + kToggleSettleMs;
    assert(decide(true, no, quiet, started, now + kToggleSettleMs).execution == Execution::Idle);

    // Allow: current first (also reductions, also while locked or charging).
    assert(decide(true, allowed(8), fresh(4, false, 1, 16), m, now).action == Action::SetCurrent);
    assert(decide(true, allowed(6), fresh(2, true, 0, 16), m, now).action == Action::SetCurrent);
    Observation noCur = fresh(4, false, 0);
    noCur.hasCurrent = false;
    assert(decide(true, allowed(), noCur, m, now).action == Action::SetCurrent);
    // F03: a written current (acknowledged or not) is never evidence; only a
    // readback from a sample after the write is.
    Memory cm;
    recordWrite(cm, Action::SetCurrent, 16, now);
    noCur.statusAtMs = now + 1000;
    d = decide(true, allowed(), noCur, cm, now + 1000);                        // missing readback
    assert(d.action == Action::None && d.execution == Execution::CurrentUnconfirmed);
    Observation oldCur = fresh(4, false, 0, 10);                               // written, not applied yet
    oldCur.statusAtMs = now + 1000;
    d = decide(true, allowed(), oldCur, cm, now + 1000);
    assert(d.action == Action::None && d.execution == Execution::CurrentUnconfirmed);
    oldCur.statusAtMs = now + kCurrentRetryMs;
    assert(decide(true, allowed(), oldCur, cm, now + kCurrentRetryMs).action == Action::SetCurrent);
    Observation preWrite = fresh(4, false, 0, 16);                             // equal, but not after the write
    preWrite.statusAtMs = now;
    assert(decide(true, allowed(), preWrite, cm, now + 1000).execution == Execution::CurrentUnconfirmed);
    Observation readback = fresh(4, false, 0, 16);
    readback.statusAtMs = now + 1;
    assert(decide(true, allowed(), readback, cm, now + 1000).action == Action::Start);
    // Superseded higher current: configured 10, limit now 8: current first, no unlock.
    d = decide(true, allowed(8), fresh(4, false, 1, 10), m, now);
    assert(d.action == Action::SetCurrent && d.execution == Execution::CurrentUnconfirmed);
    assert(decide(true, allowed(8), fresh(4, false, 0, 16), cm, now + 1000).action == Action::SetCurrent);
    Memory cm8;
    recordWrite(cm8, Action::SetCurrent, 8, now);
    assert(decide(true, allowed(8), fresh(4, false, 0, 16), cm8, now + 1000).action == Action::None);
    assert(decide(true, allowed(8), fresh(4, false, 0, 16), cm8, now + kCurrentRetryMs).action ==
           Action::SetCurrent);
    // Unlock, then start only on st 4.
    assert(decide(true, allowed(), fresh(4, false, 1), m, now).action == Action::Unlock);
    assert(decide(true, allowed(), fresh(6, false, -1), m, now).action == Action::Unlock);
    Memory lm;
    recordWrite(lm, Action::Unlock, 0, now);
    assert(decide(true, allowed(), fresh(4, false, 1), lm, now + 1000).action == Action::None);
    assert(decide(true, allowed(), fresh(4, false, 1), lm, now + kLockRetryMs).action == Action::Unlock);
    assert(decide(true, allowed(), fresh(4, false, 0), m, now).action == Action::Start);
    Observation override = fresh(4, false, 0);
    override.overridePaused = true;
    assert(decide(true, allowed(), override, m, now).action == Action::Resume);
    for (int other : {0, 1, 2, 3, 5, 10}) {
        const Decision o = decide(true, allowed(), fresh(other, other == 1 || other == 2, 0), m, now);
        assert(o.action == Action::None && o.execution == Execution::Idle);
    }
    assert(decide(true, allowed(), fresh(4, true, 0), m, now).action == Action::None);  // ≥0.5 kW
    // START blocked 90 s after a START write unless charging is observed.
    Memory st4;
    recordWrite(st4, Action::Start, 0, now);
    Observation waiting = fresh(4, false, 0);
    waiting.statusAtMs = now + 59000;   // the observed ~59 s late START
    observe(st4, waiting);
    d = decide(true, allowed(), waiting, st4, now + 59000);
    assert(d.action == Action::None && d.execution == Execution::StartUnconfirmed);
    waiting.status = 10;
    assert(decide(true, allowed(), waiting, st4, now + 59000).execution == Execution::StartUnconfirmed);
    waiting.status = 4;
    waiting.statusAtMs = now + kToggleSettleMs;
    assert(decide(true, allowed(), waiting, st4, now + kToggleSettleMs).action == Action::Start);
    Observation charging = fresh(1, true, 0);
    charging.statusAtMs = now + 20000;
    observe(st4, charging);
    assert(!st4.startValid);
    // Positive actions need BLE, a fresh status, and no unresolved STOP.
    Observation up = fresh(4, false, 1);
    up.bleConnected = false;
    assert(decide(true, allowed(), up, m, now).action == Action::None);
    up = fresh(4, false, 1);
    up.statusAtMs = now - kMaxStatusAgeMs - 1;
    d = decide(true, allowed(), up, m, now);
    assert(d.action == Action::None && d.execution == Execution::StatusStale);
    up.hasStatus = false;
    assert(decide(true, allowed(), up, m, now).action == Action::None);
    Memory pending;
    recordWrite(pending, Action::Stop, 0, now);
    d = decide(true, allowed(), fresh(4, false, 1, 8), pending, now);
    assert(d.action == Action::None && d.execution == Execution::StopUnconfirmed);

    assert(classifyReply("", false) == ActionResult::NotSent);
    assert(classifyReply(ack, false) == ActionResult::NotSent);
    assert(classifyReply("", true) == ActionResult::Unacknowledged);
    assert(classifyReply("{\"error\":{\"code\":6}}", true) == ActionResult::Unacknowledged);
    assert(classifyReply("nope", true) == ActionResult::Unacknowledged);
    assert(classifyReply(ack, true) == ActionResult::Acknowledged);
}

// ---------------- glue scenarios (real wb_charge_control.cpp) ----------------

// 2026-12-06: the car was unlocked outside the controller and queued (st 10);
// the deny arrived while queued; charging started later.
int incidentReplay() {
    WallboxBLE b;
    managedMax(b, 0);
    assert(send(b, allow(C1, 2, ep(b))).result == Result::Accepted);
    b.poll(st(10).c_str());                                   // queued: nothing to do
    assert(b.wire.size() == 1 && execution(b) == "idle");
    assert(send(b, deny(C1, 3, ep(b))).result == Result::Accepted);
    assert(b._desiredWake.exchange(false));
    b.expect("w_lck", "1", ack);
    b.expect("r_sta", "null", lockReply(1).c_str());
    b.poll(st(10).c_str());
    assert(writes(b, "w_lck") == 1 && writes(b, "w_cha") == 0);
    b.poll(st(10).c_str());
    assert(execution(b) == "cannot_stop_queued" && writes(b, "w_cha") == 0);
    nativeNow += 10000;
    b.expect("r_dat", "null", st(1, 16, "3.6").c_str());       // fresh pre-read
    b.expect("w_cha", "2", ack);
    b.poll(st(1, 16, "3.6").c_str());
    assert(writes(b, "w_cha") == 1 && lastResult(b) == "acknowledged");
    for (int i = 0; i < 12; ++i) {                            // 2 minutes paused: no toggles
        nativeNow += 10000;
        if (i == 0) b.expect("r_dat", "null", st(4).c_str()); // st 1 -> 4 blip confirm
        b.poll(st(4).c_str());
        assert(execution(b) == "idle");
    }
    b._observeSessionLock(lockReply(1, 6).c_str());           // unplugged, locked
    b.poll(st(6).c_str());
    const auto snap = b._sessionObservation.snapshot();
    assert(snap.plug == obs::Plug::Disconnected && execution(b) == "idle");
    assert(writes(b, "w_cha") == 1 && b.expected.empty());
    return 0;
}

// Cancel (deny) while Power Boost holds the session waiting (st 10), unplug,
// replug locked (st 6), then allow again: no latch, no fault, normal start.
int boostCancel() {
    WallboxBLE b;
    managedMax(b, 0);
    send(b, allow(C1, 2, ep(b)));
    b.poll(st(10).c_str());
    send(b, deny(C1, 3, ep(b)));
    b.expect("w_lck", "1", ack);
    b.expect("r_sta", "null", lockReply(1).c_str());
    b.poll(st(10).c_str());
    b.poll(st(10).c_str());
    assert(execution(b) == "cannot_stop_queued");
    nativeNow += 10000;
    b.poll(st(0).c_str());                                    // unplugged
    assert(execution(b) == "idle");
    nativeNow += 10000;
    b._observeSessionLock(lockReply(1, 19).c_str());
    b.poll(st(6).c_str());                                    // replugged, locked
    assert(b._sessionObservation.snapshot().plug == obs::Plug::Connected);
    assert(execution(b) == "idle" && writes(b, "w_cha") == 0);
    send(b, allow(C1, 4, ep(b), 10, 120));
    b.expect("w_mxI", "10", ack);
    b.poll(st(6).c_str());
    b.expect("w_lck", "0", ack);
    b.expect("r_sta", "null", lockReply(0).c_str());
    b.poll(st(6, 10).c_str());
    b.expect("r_dat", "null", st(4, 10).c_str());
    b.expect("w_cha", "1", ack);
    b.poll(st(4, 10).c_str());
    assert(writes(b, "w_cha") == 1 && writes(b, "w_lck") == 2);
    nativeNow += 60000;                                       // START not taken yet
    b.poll(st(4, 10).c_str());
    assert(execution(b) == "start_unconfirmed" && writes(b, "w_cha") == 1);
    nativeNow += 10000;
    b.poll(st(1, 10, "6.9").c_str());
    assert(execution(b) == "idle" && b.expected.empty());
    return 0;
}

int superseded() {
    // A deny between the decision and the write cancels a START (not_sent).
    WallboxBLE b;
    managedMax(b, 0);
    send(b, allow(C1, 2, ep(b)));
    b.expect("r_dat", "null", st(4).c_str());
    b.beforeCommit = [&b] { assert(send(b, deny(C1, 3, ep(b))).result == Result::Accepted); };
    b.poll(st(4).c_str());
    assert(writes(b, "w_cha") == 0 && lastResult(b) == "not_sent");
    assert(!b._execMemory.startValid);
    b.expect("w_lck", "1", ack);
    b.expect("r_sta", "null", lockReply(1).c_str());
    b.poll(st(4).c_str());
    // A newer allow with another current cancels the older current write.
    send(b, allow(C1, 4, ep(b), 16));
    b.beforeCommit = [&b] { send(b, allow(C1, 5, ep(b), 8)); };
    b.poll(st(4, 32).c_str());
    assert(writes(b, "w_mxI") == 0 && lastResult(b) == "not_sent");
    b.expect("w_mxI", "8", ack);
    b.poll(st(4, 32).c_str());
    // A START whose fresh pre-read no longer shows st 4 is not sent.
    b.expect("w_lck", "0", ack);
    b.expect("r_sta", "null", lockReply(0).c_str());
    b.poll(st(4, 8).c_str());
    b.expect("r_dat", "null", st(10, 8).c_str());
    b.poll(st(4, 8).c_str());
    assert(writes(b, "w_cha") == 0 && lastResult(b) == "not_sent" && b.expected.empty());
    return 0;
}

// O01: a STOP is never repeated while it may still take effect (settle window).
int repeatedStop() {
    // Unacknowledged STOP, still started: one repeat, only after the window.
    WallboxBLE b;
    managedMax(b, 1);
    b.expect("r_dat", "null", st(2).c_str());
    b.expect("w_cha", "2", "");                               // written, no reply
    b.poll(st(2).c_str());
    assert(lastResult(b) == "unacknowledged");
    const uint64_t stopAt = nativeNow;
    while (nativeNow + 10000 < stopAt + kToggleSettleMs) {
        nativeNow += 10000;
        b.poll(st(2).c_str());
        assert(execution(b) == "stop_unconfirmed" && writes(b, "w_cha") == 1);
    }
    nativeNow += 10000;                                       // first sample after the window
    b.expect("r_dat", "null", st(2).c_str());
    b.expect("w_cha", "2", ack);
    b.poll(st(2).c_str());
    assert(writes(b, "w_cha") == 2);
    nativeNow += 10000;
    b.poll(st(4).c_str());
    assert(execution(b) == "idle" && b.expected.empty());

    // A first STOP that takes effect late (40 s): no second STOP, ever.
    WallboxBLE c;
    managedMax(c, 1);
    c.expect("r_dat", "null", st(2).c_str());
    c.expect("w_cha", "2", ack);
    c.poll(st(2).c_str());
    for (int i = 1; i <= 12; ++i) {
        nativeNow += 10000;
        c.poll(st(i < 4 ? 2 : 4).c_str());
        assert(writes(c, "w_cha") == 1);
        assert(execution(c) == (i < 4 ? "stop_unconfirmed" : "idle"));
    }
    assert(c.expected.empty());
    return 0;
}

// F03: UNLOCK/START only on an observed configured current equal to the
// latest limit, read back after the last current write.
int currentEvidence() {
    WallboxBLE b;
    managedMax(b, 1);
    send(b, allow(C1, 2, ep(b), 16));
    b.expect("w_mxI", "16", "");                              // unacknowledged
    b.poll(st(4, 10).c_str());
    assert(lastResult(b) == "unacknowledged" && execution(b) == "current_unconfirmed");
    nativeNow += 10000;
    b.poll(st(4, 10).c_str());                                // not applied yet, paced
    assert(writes(b, "w_mxI") == 1 && writes(b, "w_lck") == 0);
    assert(execution(b) == "current_unconfirmed");
    nativeNow += 10000;
    b.expect("w_mxI", "16", ack);                             // acknowledged, still not applied
    b.poll(st(4, 10).c_str());
    b.poll(st(4, 10).c_str());
    assert(writes(b, "w_mxI") == 2 && writes(b, "w_lck") == 0);
    // Readback 16; the limit drops to 8 before the UNLOCK commitment.
    nativeNow += 10000;
    b.beforeCommit = [&b] { send(b, allow(C1, 3, ep(b), 8)); };
    b.poll(st(4, 16).c_str());
    assert(writes(b, "w_lck") == 0 && lastResult(b) == "not_sent");
    // Configured 16 > limit 8: current first, then unlock on readback 8.
    b.expect("w_mxI", "8", ack);
    b.poll(st(4, 16).c_str());
    b.expect("w_lck", "0", ack);
    b.expect("r_sta", "null", lockReply(0).c_str());
    b.poll(st(4, 8).c_str());
    // The limit drops to 6 between the START decision and its commitment.
    b.expect("r_dat", "null", st(4, 8).c_str());
    b.beforeCommit = [&b] { send(b, allow(C1, 4, ep(b), 6)); };
    b.poll(st(4, 8).c_str());
    assert(writes(b, "w_cha") == 0 && lastResult(b) == "not_sent" && !b._execMemory.startValid);
    b.expect("w_mxI", "6", ack);
    b.poll(st(4, 8).c_str());
    b.expect("r_dat", "null", st(4, 6).c_str());
    b.expect("w_cha", "1", ack);
    b.poll(st(4, 6).c_str());
    assert(writes(b, "w_cha") == 1 && b.expected.empty());
    return 0;
}

// K3.3: the fresh pre-read before START/resume must itself confirm the
// configured current; an earlier confirming observation is not enough.
int prereadCurrent() {
    const char* noCur = "{\"r\":{\"st\":4,\"cp\":0}}";
    for (int resume = 0; resume < 2; ++resume) {
        WallboxBLE b;
        managedMax(b, 0);
        b.paused = resume == 1;
        send(b, allow(C1, 2, ep(b), 6));
        b.expect("r_dat", "null", st(4, 16).c_str());         // earlier 6 A, pre-read 16 A
        b.poll(st(4, 6).c_str());
        assert(writes(b, "w_cha") == 0 && writes(b, "s_cmode") == 0 && lastResult(b) == "not_sent");
        b.expect("w_mxI", "6", ack);                          // 16 > limit: current first
        b.poll(st(4, 16).c_str());
        nativeNow += 10000;
        b.expect("r_dat", "null", noCur);                     // earlier 6 A, pre-read without cur
        b.poll(st(4, 6).c_str());
        assert(writes(b, "w_cha") == 0 && writes(b, "s_cmode") == 0 && lastResult(b) == "not_sent");
        nativeNow += 10000;
        b.expect("r_dat", "null", st(4, 6).c_str());          // confirmed by the newest sample
        if (resume) b.expect("s_cmode", "{\"mode\":0}", ack);
        else b.expect("w_cha", "1", ack);
        b.poll(st(4, 6).c_str());
        assert(writes(b, resume ? "s_cmode" : "w_cha") == 1 && b.expected.empty());
    }
    return 0;
}

int bootManaged() {
    WallboxBLE b;
    b.setDesiredManaged(true);
    assert(b.chargeManaged());
    b._observeSessionLock(lockReply(0).c_str());
    b.expect("r_dat", "null", st(1, 16, "7").c_str());
    b.plus = true;                                            // Plus family stop par
    b.expect("w_cha", "0", ack);
    b.poll(st(1, 16, "7").c_str());
    assert(std::string(control(b).desiredReason) == "no_controller");
    nativeNow += 10000;
    b.expect("r_dat", "null", st(4).c_str());                 // st 1 -> 4 blip confirm
    b.expect("w_lck", "1", ack);
    b.expect("r_sta", "null", lockReply(1).c_str());
    b.poll(st(4).c_str());
    assert(b.expected.empty());
    return 0;
}

int linkAndStale() {
    WallboxBLE b;
    managedMax(b, 1);
    send(b, allow(C1, 2, ep(b)));
    b.expect("w_lck", "0", ack);
    b.expect("r_sta", "null", lockReply(0).c_str());
    b.poll(st(4).c_str());
    nativeNow += wb_desired::kMaxStatusAgeMs + 1;
    b._runDesiredExecutor();                                  // no fresh r_dat
    assert(execution(b) == "status_stale" && writes(b, "w_cha") == 0);
    b.connected = false;
    b._observeSessionLink();
    b._runDesiredExecutor();
    assert(execution(b) == "ble_disconnected" && b.expected.empty());
    // Lease expiry wakes the executor without a message.
    b.connected = true;
    b._observeSessionLink();
    send(b, allow(C1, 3, ep(b), 16, 10));
    const std::string expired = ep(b);
    b._runDesiredExecutor();
    b._desiredWake = false;
    b._desiredTick();
    assert(!b._desiredWake);
    nativeNow += 10000;
    b._desiredTick();
    assert(b._desiredWake && std::string(control(b).desiredReason) == "lease_expired");
    // The tick ended the adoption: the expired epoch's ALLOW is rejected; the
    // controller re-adopts with a deny and the new epoch, then allows again.
    assert(!b._desired.controller[0] && ep(b) != expired);
    assert(send(b, allow(C1, 4, expired, 16, 60)).result == Result::Rejected);
    assert(std::string(control(b).desiredReason) == "lease_expired");
    assert(send(b, deny(C1, 5, ep(b))).result == Result::Accepted);
    assert(send(b, allow(C1, 6, ep(b), 16, 60)).result == Result::Accepted);
    assert(std::string(control(b).desiredReason) == "allowed");
    return 0;
}

int legacyPaths() {
    WallboxBLE b;
    b.setDesiredManaged(false);
    // Unmanaged: one-shot commands through the fresh-state stop guard.
    wb_cmd::Plan p = wb_cmd::buildCommand("stop", "", "", "", "");
    assert(p.outcome == wb_cmd::Plan::ENQUEUE && p.met == "w_cha" && p.par == "2");
    assert(b.enqueueRequest(p.met.c_str(), p.par.c_str()) != 0);
    b.expect("r_dat", "null", st(4).c_str());
    assert(b.drain() == wb_stop_guard::skippedReply(wb_stop_guard::Kind::Stop));  // never on st 4
    assert(b.enqueueRequest("w_cha", "2") != 0);
    b.expect("r_dat", "null", st(1).c_str());
    b.expect("w_cha", "2", ack);
    assert(b.drain() == ack);
    assert(b.enqueueRequest("w_lck", "1") != 0);
    b.expect("w_lck", "1", ack);
    assert(b.drain() == ack);
    // Managed: every charge entry point (they consult the global) is refused.
    wallboxBLE.setDesiredManaged(false);
    send(wallboxBLE, deny(C1, 1, ep(wallboxBLE)));
    for (const char* action : {"start", "stop", "resume", "lock", "unlock", "current"}) {
        p = wb_cmd::buildCommand(action, "16", "", "", "");
        assert(p.outcome == wb_cmd::Plan::RESPOND && p.statusCode == 409);
        assert(p.responseJson == WallboxBLE::managedReply());
    }
    for (const char* met : {"w_cha", "w_lck", "w_mxI", "s_cmode"}) {
        p = wb_cmd::buildCommand("bapi", "", "", met, "1");
        assert(p.outcome == wb_cmd::Plan::RESPOND && p.statusCode == 409);
    }
    p = wb_cmd::buildCommand("bapi", "", "", "r_dat", "null");
    assert(p.outcome == wb_cmd::Plan::ENQUEUE);
    std::string published;
    for (const char* topic : {"charging", "resume_schedule"}) {
        assert(!wb_charging_command::handle(topic, "start",
            [&published](const String& body) { published = body; }));
        assert(published == WallboxBLE::managedReply());
    }
    assert(!wb_charging_command::handles("recover_resume"));
    // Queued before the deny: refused at the drain.
    WallboxBLE q;
    q.setDesiredManaged(false);
    assert(q.enqueueRequest("w_mxI", "6") != 0);
    send(q, deny(C1, 1, ep(q)));
    assert(q.drain() == WallboxBLE::managedReply() && q.wire.empty());
    // Managed flips between the drain check and the write: refused at the commitment.
    WallboxBLE r;
    r.setDesiredManaged(false);
    assert(r.enqueueRequest("w_lck", "0") != 0);
    r.beforeCommit = [&r] { send(r, deny(C1, 1, ep(r))); };
    assert(r.drain().empty() && r.wire.empty());
    assert(b.expected.empty());
    return 0;
}

bool released(WallboxBLE& b) {
    return !b.chargeManaged() && std::string(control(b).desiredReason) == "released" &&
           execution(b) == "unmanaged" && !b._desired.controller[0];
}

// F05: a release is verified by the gateway before the charger is handed back.
int releaseScenario() {
    {   // Release while charging: STOP, LOCK, then released.
        WallboxBLE b;
        managedMax(b, 0);
        send(b, allow(C1, 2, ep(b)));
        b.poll(st(1, 16, "7").c_str());
        assert(execution(b) == "idle");
        const std::string before = ep(b);
        assert(send(b, release(C1, 3, ep(b))).result == Result::Accepted);
        assert(b.chargeManaged() && std::string(control(b).desiredReason) == "releasing");
        b.expect("r_dat", "null", st(1, 16, "7").c_str());
        b.expect("w_cha", "2", ack);
        b.poll(st(1, 16, "7").c_str());
        assert(b.chargeManaged() && writes(b, "w_cha") == 1);
        nativeNow += 10000;
        b.expect("r_dat", "null", st(4).c_str());             // st 1 -> 4 blip confirm
        b.expect("w_lck", "1", ack);
        b.expect("r_sta", "null", lockReply(1).c_str());
        b.poll(st(4).c_str());
        assert(b.chargeManaged());
        b.poll(st(4).c_str());
        assert(released(b) && ep(b) != before && b.expected.empty());
        // Replays of the old pair cannot undo the release.
        assert(send(b, allow(C1, 4, before)).reason == Reason::ControllerMismatch);
        assert(send(b, deny(C1, 4, before)).reason == Reason::AdoptionMismatch);
        assert(!b.chargeManaged());
        b.poll(st(1).c_str());                                // nothing enforced any more
        assert(writes(b, "w_cha") == 1 && b.expected.empty());
    }
    {   // st 2 (started, locked): STOP, then released.
        WallboxBLE b;
        managedMax(b, 1);
        send(b, release(C1, 2, ep(b)));
        b.expect("r_dat", "null", st(2).c_str());
        b.expect("w_cha", "2", ack);
        b.poll(st(2).c_str());
        assert(b.chargeManaged());
        nativeNow += 10000;
        b.poll(st(4).c_str());
        assert(released(b) && b.expected.empty());
    }
    {   // Power Boost queued (st 10/3): remains releasing until resolved.
        WallboxBLE b;
        managedMax(b, 1);
        send(b, release(C1, 2, ep(b)));
        for (int q : {10, 3, 10}) {
            nativeNow += 10000;
            b.poll(st(q).c_str());
            assert(b.chargeManaged() && execution(b) == "cannot_stop_queued");
        }
        nativeNow += 10000;
        b.poll(st(0).c_str());
        assert(released(b) && b.wire.size() == 4);
    }
    {   // START written, not yet effective: releasing until a not-started
        // sample after the settle window.
        WallboxBLE b;
        managedMax(b, 0);
        send(b, allow(C1, 2, ep(b)));
        b.expect("r_dat", "null", st(4).c_str());
        b.expect("w_cha", "1", ack);
        b.poll(st(4).c_str());
        const uint64_t startAt = nativeNow;
        send(b, release(C1, 3, ep(b)));
        b.expect("w_lck", "1", ack);
        b.expect("r_sta", "null", lockReply(1).c_str());
        b.poll(st(4).c_str());
        while (nativeNow + 10000 < startAt + kToggleSettleMs) {
            nativeNow += 10000;
            b.poll(st(4).c_str());
            assert(b.chargeManaged() && execution(b) == "start_unconfirmed");
        }
        nativeNow += 10000;
        b.poll(st(4).c_str());
        assert(released(b) && writes(b, "w_cha") == 1 && b.expected.empty());
    }
    {   // STOP unconfirmed: releasing until the STOP is resolved.
        WallboxBLE b;
        managedMax(b, 1);
        send(b, release(C1, 2, ep(b)));
        b.expect("r_dat", "null", st(2).c_str());
        b.expect("w_cha", "2", "");
        b.poll(st(2).c_str());
        nativeNow += 10000;
        b.poll(st(2).c_str());
        assert(b.chargeManaged() && execution(b) == "stop_unconfirmed");
        nativeNow += 10000;
        b.poll(st(4).c_str());
        assert(released(b) && b.expected.empty());
    }
    {   // Stale or missing status, BLE down: releasing; a deny cancels it.
        WallboxBLE b;
        managedMax(b, 1);
        send(b, release(C1, 2, ep(b)));
        b._runDesiredExecutor();                              // no r_dat yet
        assert(b.chargeManaged() && execution(b) == "status_stale");
        b.poll(st(4).c_str());
        assert(released(b));
        WallboxBLE c;
        managedMax(c, 1);
        c.poll(st(4).c_str());
        send(c, release(C1, 2, ep(c)));
        nativeNow += kMaxStatusAgeMs + 1;
        c._observeSessionLock(lockReply(1).c_str());          // lock fresh, status stale
        c._runDesiredExecutor();
        assert(c.chargeManaged() && execution(c) == "status_stale");
        c.connected = false;
        c._observeSessionLink();
        c._runDesiredExecutor();
        assert(c.chargeManaged() && execution(c) == "ble_disconnected");
        assert(send(c, deny(C1, 3, ep(c))).result == Result::Accepted);
        assert(c.chargeManaged() && std::string(control(c).desiredReason) == "denied");
        c.connected = true;
        c._observeSessionLink();
        c._observeSessionLock(lockReply(1).c_str());          // a new link needs a new lock read
        c.poll(st(4).c_str());
        assert(c.chargeManaged() && execution(c) == "idle" && c.expected.empty());
    }
    assert(wb_cmd::buildCommand("lock", "", "", "", "").outcome == wb_cmd::Plan::ENQUEUE);
    return 0;
}

void observationV2() {
    WallboxBLE b;
    managedMax(b, 1);
    send(b, allow(C1, 2, ep(b), 10, 60));
    b.expect("w_lck", "0", ack);
    b.expect("r_sta", "null", lockReply(0).c_str());
    b.poll(st(4, 10).c_str());
    obs::Snapshot s;
    assert(b.copySessionObservation(s));
    JsonDocument d;
    assert(deserializeJson(d, obs::serialize(s, "boot")) == DeserializationError::Ok);
    assert(d["version"] == 2 && d["managed"] == true && d["controller"] == C1);
    assert(d["desired_seq"] == 2 && d["charging_allowed"] == true && d["current_limit_a"] == 10);
    const int64_t lease = d["lease_remaining_ms"].as<int64_t>();
    assert(lease > 59900 && lease <= 60000 && d["desired_reason"] == "allowed");
    assert(d["adoption"] == ep(b) && ep(b).size() == 8);
    assert(d["execution"] == "applying" && d["last_action"] == "unlock");
    assert(d["last_action_result"] == "acknowledged" && d["last_action_uptime_ms"] == nativeNow);
    for (const char* removed : {"start_ready", "start_blocked_reason", "resume_state",
                                "recovery_required"})
        assert(d[removed].isUnbound());
    // The lease countdown alone is not an event; a desired change is.
    const uint64_t seq = s.sequence;
    nativeNow += 1000;
    assert(b.copySessionObservation(s) && s.sequence == seq);
    send(b, deny(C1, 3, ep(b)));
    assert(b.copySessionObservation(s) && s.sequence == seq + 1);
    assert(s.reason == obs::Reason::Desired && !s.control.chargingAllowed);
    assert(s.control.currentLimitA == 0 && s.control.leaseRemainingMs == -1);
    // plug_state for st 6 only on MAX app fw 6.14.7 with a fresh charger_status.
    b._observeSessionLock(lockReply(1, 19).c_str());
    b.poll(st(6, 10).c_str());
    assert(b._sessionObservation.snapshot().plug == obs::Plug::Connected);
    nativeNow += obs::kMaxChargerStatusAgeMs + 1;
    b.poll(st(6, 10).c_str());
    assert(b._sessionObservation.snapshot().plug == obs::Plug::Unknown);
    b._chgAppFw = "6.13.3";
    b._observeSessionLock(lockReply(1, 6).c_str());
    b.poll(st(6, 10).c_str());
    assert(b._sessionObservation.snapshot().plug == obs::Plug::Unknown);
    // Stale r_dat: plug unknown.
    b._chgAppFw = "6.14.7";
    b.poll(st(4, 10).c_str());
    assert(b._sessionObservation.snapshot().plug == obs::Plug::Connected);
    nativeNow += obs::kMaxStatusAgeMs + 1;
    assert(b.copySessionObservation(s) && s.plug == obs::Plug::Unknown);
}

void sizes() {
    obs::Snapshot s;
    s.sequence = s.uptimeMs = s.statusUptimeMs = s.lockUptimeMs = s.chargerStatusUptimeMs =
        s.sessionMarker = UINT64_MAX;
    s.linkEpoch = s.usid = UINT32_MAX;
    s.plug = obs::Plug::Disconnected;
    s.reason = obs::Reason::BleDisconnected;
    s.hasStatus = s.hasPower = s.hasUsid = s.hasSessionMarker = s.hasChargerStatus = true;
    s.status = s.chargerStatus = INT_MAX;
    s.powerKw = -FLT_MIN * 1.2345678f;
    s.lock = obs::Lock::Locked;
    s.protocol = obs::Protocol::MaxPlus;
    s.hasConfiguredCurrent = true;
    s.configuredCurrentA = 255;
    for (int i = 0; i < 3; ++i) {
        s.hasPhaseCurrent[i] = true;
        s.phaseDeciAmps[i] = 65535;
    }
    s.powerBoost.activation = wb_power_boost::Activation::Disabled;
    s.powerBoost.limitA = wb_power_boost::kMaxLimitA;
    s.powerBoost.uptimeMs = UINT64_MAX;
    obs::Control& c = s.control;
    c.managed = true;
    std::memset(c.controller, 'f', kControllerMax);
    c.desiredSeq = UINT32_MAX;
    c.chargingAllowed = true;
    c.currentLimitA = 32;
    c.leaseRemainingMs = INT64_MAX;
    c.desiredReason = "lease_expired";
    c.execution = "current_unconfirmed";
    std::memset(c.adoption, 'f', kAdoptionLen);
    c.lastAction = "current";
    c.lastActionResult = "unacknowledged";
    c.hasLastAction = true;
    c.lastActionUptimeMs = UINT64_MAX;
    const size_t observation = obs::serialize(s, "0123456789abcdef0123456789abcdef").size();
    Message m;
    std::memset(m.controller, 'f', kControllerMax);
    m.seq = INT32_MAX;
    Outcome o;
    o.reason = Reason::AdoptionMismatch;
    std::memset(o.adoption, 'f', kAdoptionLen);
    const size_t response = responseJson(o, &m).size();
    std::printf("observation_max_bytes=%zu response_max_bytes=%zu\n", observation, response);
    // PubSubClient::publish: header (5) + topic length (2) + topic + payload
    // within the MQTT buffer, leaving room for a 64-char device id.
    const size_t topic = std::strlen("wallbox//session_observation") + 64;
    assert(5 + 2 + topic + observation <= obs::kMqttBufferBytes);
    assert(response < 256);
}

// ---------------- cross-component contract vectors ----------------

uint32_t epochOf(JsonObjectConst o) {
    const char* hex = o["new_adoption"] | "0";
    return static_cast<uint32_t>(std::strtoul(hex, nullptr, 16));
}

bool has(JsonObjectConst o, const char* key) { return !o[key].isUnbound(); }

bool matches(const char* actual, JsonVariantConst want) {
    if (want.isNull()) return actual == nullptr || !actual[0];
    return actual && std::strcmp(actual, want.as<const char*>()) == 0;
}

// One step: deliver `message` (or the gateway event) and check every key
// present in `expect`.
bool step(State& s, JsonObjectConst st) {
    const uint64_t now = st["now_ms"].as<uint64_t>();
    Outcome o;
    if (st["event"] == "release_verified") {
        completeRelease(s, epochOf(st));
        o.result = Result::Accepted;
        o.reason = Reason::None;
    } else {
        std::string payload;
        serializeJson(st["message"], payload);
        Message m;
        parse(payload.c_str(), payload.size(), 32, m);
        o = accept(s, m, now, epochOf(st));
    }
    JsonObjectConst e = st["expect"];
    const uint64_t check = st["check_ms"].is<uint64_t>() ? st["check_ms"].as<uint64_t>() : now;
    const Permission p = permission(s, check);
    bool ok = true;
    if (e["result"].is<const char*>()) ok &= matches(resultName(o.result), e["result"]);
    if (has(e, "reason")) ok &= matches(reasonName(o.reason), e["reason"]);
    if (has(e, "managed")) ok &= s.managed == e["managed"].as<bool>();
    if (has(e, "controller")) ok &= matches(s.controller, e["controller"]);
    if (has(e, "seq")) ok &= s.seq == e["seq"].as<uint32_t>();
    if (has(e, "adoption")) ok &= matches(s.adoption, e["adoption"]);
    if (has(e, "charging_allowed")) ok &= p.allowed == e["charging_allowed"].as<bool>();
    if (has(e, "desired_reason")) ok &= matches(desiredReasonName(p.reason), e["desired_reason"]);
    if (!ok)
        std::fprintf(stderr, "  step failed: %s %s managed=%d controller=%s seq=%u adoption=%s reason=%s\n",
                     resultName(o.result), reasonName(o.reason) ? reasonName(o.reason) : "null",
                     s.managed, s.controller, s.seq, s.adoption, desiredReasonName(p.reason));
    return ok;
}

int vectors(const char* path) {
    std::ifstream in(path);
    if (!in) return 3;
    std::stringstream text;
    text << in.rdbuf();
    JsonDocument doc;
    if (deserializeJson(doc, text.str()) != DeserializationError::Ok) return 3;
    JsonArrayConst list = doc["vectors"].as<JsonArrayConst>();
    if (list.size() < 12) return 3;
    int failures = 0;
    for (JsonObjectConst v : list) {
        JsonObjectConst before = v["state_before"];
        State s = boot(before["managed"].as<bool>(),
                       static_cast<uint32_t>(std::strtoul(before["adoption"] | "0", nullptr, 16)));
        if (before["controller"].is<const char*>()) {
            std::snprintf(s.controller, sizeof(s.controller), "%s", before["controller"].as<const char*>());
            s.kind = Kind::Deny;
        }
        s.seq = before["seq"].as<uint32_t>();
        bool ok = true;
        if (v["steps"].is<JsonArrayConst>()) {
            for (JsonObjectConst st : v["steps"].as<JsonArrayConst>()) ok = ok && step(s, st);
        } else {
            ok = step(s, v);
        }
        if (!ok) {
            std::fprintf(stderr, "vector failed: %s\n", v["name"].as<const char*>());
            ++failures;
        } else {
            std::printf("ok %s\n", v["name"].as<const char*>());
        }
    }
    return failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "";
    if (scenario.empty()) {
        parsing();
        acceptance();
        retiredController();
        lease();
        decisions();
        observationV2();
        return 0;
    }
    if (scenario == "vectors" && argc == 3) return vectors(argv[2]);
    if (scenario == "sizes") { sizes(); return 0; }
    if (scenario == "incident-2026-12-06") return incidentReplay();
    if (scenario == "power-boost-cancel") return boostCancel();
    if (scenario == "superseded-positive") return superseded();
    if (scenario == "repeated-stop") return repeatedStop();
    if (scenario == "boot-managed") return bootManaged();
    if (scenario == "link-and-stale") return linkAndStale();
    if (scenario == "legacy-paths") return legacyPaths();
    if (scenario == "release") return releaseScenario();
    if (scenario == "current-evidence") return currentEvidence();
    if (scenario == "preread-current") return prereadCurrent();
    return 2;
}
