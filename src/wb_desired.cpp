// See wb_desired.h and docs/desired-state-contract.md.
#include "wb_desired.h"

#include <ArduinoJson.h>
#include <string.h>

namespace wb_desired {

namespace {

bool validController(const char* c) {
    if (!c) return false;
    const size_t n = strlen(c);
    if (n < 8 || n > kControllerMax) return false;
    for (size_t i = 0; i < n; ++i) {
        const char ch = c[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    }
    return true;
}

bool intIn(JsonVariantConst v, int lo, int hi, int& out) {
    if (!v.is<int32_t>()) return false;
    const int32_t n = v.as<int32_t>();
    if (n < lo || n > hi) return false;
    out = n;
    return true;
}

}  // namespace

bool parse(const char* payload, size_t len, int ceilingA, Message& out) {
    out = Message();
    if (!payload) return false;
    JsonDocument d;
    if (deserializeJson(d, payload, len) != DeserializationError::Ok || !d.is<JsonObject>())
        return false;
    int v = 0;
    if (!intIn(d["v"], 2, 2, v)) return false;
    JsonVariantConst controller = d["controller"];
    if (!controller.is<const char*>() || !validController(controller.as<const char*>()))
        return false;
    int seq = 0;
    if (!intIn(d["seq"], 1, INT32_MAX, seq)) return false;
    if (!d["managed"].is<bool>()) return false;
    Message m;
    strncpy(m.controller, controller.as<const char*>(), kControllerMax);
    m.seq = static_cast<uint32_t>(seq);
    if (!d["managed"].as<bool>()) {
        m.kind = Kind::Release;
    } else {
        if (!d["charging_allowed"].is<bool>()) return false;
        if (!d["charging_allowed"].as<bool>()) {
            m.kind = Kind::Deny;
        } else {
            const int hi = ceilingA > 0 && ceilingA < 32 ? ceilingA : 32;
            int lease = 0;
            if (!intIn(d["current_limit_a"], 6, hi, m.currentA)) return false;
            if (!intIn(d["lease_s"], 10, 120, lease)) return false;
            m.leaseS = static_cast<uint32_t>(lease);
            m.kind = Kind::Allow;
        }
    }
    out = m;
    return true;
}

State boot(bool persistedManaged) {
    State s;
    s.managed = persistedManaged;
    return s;
}

Outcome accept(State& s, const Message& m, uint64_t nowMs) {
    Outcome o;
    if (m.kind == Kind::None) return o;  // rejected:invalid
    const bool same = s.controller[0] && strcmp(s.controller, m.controller) == 0;
    if (m.kind != Kind::Deny && !same) {
        o.reason = Reason::ControllerMismatch;
        return o;
    }
    if (same && m.seq <= s.seq) {
        o.result = Result::Ignored;
        o.reason = Reason::Stale;
        return o;
    }
    // A deny may come from any controller: it can only take permission away.
    strncpy(s.controller, m.controller, kControllerMax);
    s.controller[kControllerMax] = '\0';
    s.seq = m.seq;
    s.kind = m.kind;
    s.managed = m.kind != Kind::Release;
    s.currentA = m.kind == Kind::Allow ? m.currentA : 0;
    s.leaseUntilMs = m.kind == Kind::Allow ? nowMs + static_cast<uint64_t>(m.leaseS) * 1000 : 0;
    o.result = Result::Accepted;
    o.reason = Reason::None;
    return o;
}

Permission permission(const State& s, uint64_t nowMs) {
    Permission p;
    if (!s.managed) return p;
    if (!s.controller[0]) {
        p.reason = DesiredReason::NoController;
    } else if (s.kind != Kind::Allow) {
        p.reason = DesiredReason::Denied;
    } else if (nowMs < s.leaseUntilMs) {
        p.allowed = true;
        p.currentA = s.currentA;
        p.leaseRemainingMs = static_cast<int64_t>(s.leaseUntilMs - nowMs);
        p.reason = DesiredReason::Allowed;
    } else {
        p.leaseRemainingMs = 0;
        p.reason = DesiredReason::LeaseExpired;
    }
    return p;
}

String responseJson(const Outcome& o, const Message* msg) {
    JsonDocument d;
    d["result"] = resultName(o.result);
    const char* reason = reasonName(o.reason);
    if (reason) d["reason"] = reason;
    else d["reason"] = nullptr;
    if (msg) {
        d["controller"] = msg->controller;
        d["seq"] = msg->seq;
    } else {
        d["controller"] = nullptr;
        d["seq"] = nullptr;
    }
    String out;
    serializeJson(d, out);
    return out;
}

const char* resultName(Result r) {
    return r == Result::Accepted ? "accepted" : r == Result::Ignored ? "ignored" : "rejected";
}

const char* reasonName(Reason r) {
    switch (r) {
    case Reason::None: return nullptr;
    case Reason::Invalid: return "invalid";
    case Reason::Stale: return "stale";
    case Reason::ControllerMismatch: return "controller_mismatch";
    }
    return nullptr;
}

const char* desiredReasonName(DesiredReason r) {
    switch (r) {
    case DesiredReason::Unmanaged: return "unmanaged";
    case DesiredReason::Allowed: return "allowed";
    case DesiredReason::Denied: return "denied";
    case DesiredReason::LeaseExpired: return "lease_expired";
    case DesiredReason::NoController: return "no_controller";
    }
    return "unmanaged";
}

bool queuedStatus(int st) {
    return st == 3 || st == 8 || st == 10 || st == 18;
}

void observe(Memory& m, const Observation& obs) {
    if (!obs.bleConnected || !obs.hasStatus) return;
    if (m.stopValid && obs.statusAtMs > m.stopAt) {
        // Stopped: confirmed. Still started after the window: unresolved, and
        // a STOP to this started session pauses it, so it may be written again.
        if (!obs.started || obs.statusAtMs - m.stopAt >= kStopRetryMs) m.stopValid = false;
    }
    if (m.startValid && obs.statusAtMs > m.startAt && obs.started) m.startValid = false;
}

Decision decide(bool managed, const Permission& p, const Observation& obs,
                const Memory& m, uint64_t nowMs) {
    Decision d;
    if (!managed) {
        d.execution = Execution::Unmanaged;
        return d;
    }
    if (!obs.bleConnected) {
        d.execution = Execution::BleDisconnected;
        return d;
    }
    const bool fresh = obs.hasStatus &&
        (nowMs <= obs.statusAtMs || nowMs - obs.statusAtMs <= kMaxStatusAgeMs);
    // A lock write is repeated only after the retry interval; the opposite
    // direction is written at once.
    const bool lockDue = !m.lockValid || m.lockWritten == p.allowed ||
        nowMs - m.lockAt >= kLockRetryMs;
    // st 6 is the MAX "locked" status (connected or not).
    const bool locked = obs.lock == 1 || (fresh && obs.status == 6);
    d.execution = Execution::Applying;
    if (!p.allowed) {
        if (fresh && obs.started) {
            if (!m.stopValid) d.action = Action::Stop;
            else if (!locked && lockDue) d.action = Action::Lock;
            else d.execution = Execution::StopUnconfirmed;
            return d;
        }
        if (!locked) {
            if (lockDue) d.action = Action::Lock;
            return d;
        }
        if (!fresh) d.execution = Execution::StatusStale;
        else if (m.stopValid) d.execution = Execution::StopUnconfirmed;
        else if (queuedStatus(obs.status)) d.execution = Execution::CannotStopQueued;
        else d.execution = Execution::Idle;
        return d;
    }
    if (!fresh) {
        d.execution = Execution::StatusStale;
        return d;
    }
    if (m.stopValid) {
        d.execution = Execution::StopUnconfirmed;
        return d;
    }
    const bool currentWrittenNow = m.currentValid && m.currentWrittenA == p.currentA;
    const bool needCurrent = obs.hasCurrent ? obs.currentA != p.currentA : !currentWrittenNow;
    if (needCurrent) {
        if (!currentWrittenNow || nowMs - m.currentAt >= kCurrentRetryMs) d.action = Action::SetCurrent;
        return d;
    }
    if (locked) {
        if (lockDue) d.action = Action::Unlock;
        return d;
    }
    const bool startBlocked = m.startValid && nowMs - m.startAt < kStartBlockMs;
    if (obs.status == 4 && !obs.started) {
        if (startBlocked) d.execution = Execution::StartUnconfirmed;
        else d.action = obs.overridePaused ? Action::Resume : Action::Start;
        return d;
    }
    d.execution = startBlocked && !obs.started ? Execution::StartUnconfirmed : Execution::Idle;
    return d;
}

void recordWrite(Memory& m, Action action, int currentA, uint64_t nowMs) {
    switch (action) {
    case Action::None: break;
    case Action::Stop:
        m.stopValid = true;
        m.stopAt = nowMs;
        m.startValid = false;
        break;
    case Action::Start:
    case Action::Resume:
        m.startValid = true;
        m.startAt = nowMs;
        m.stopValid = false;
        break;
    case Action::Lock:
    case Action::Unlock:
        m.lockValid = true;
        m.lockWritten = action == Action::Lock;
        m.lockAt = nowMs;
        break;
    case Action::SetCurrent:
        m.currentValid = true;
        m.currentAt = nowMs;
        m.currentWrittenA = currentA;
        break;
    }
}

const char* actionName(Action a) {
    switch (a) {
    case Action::None: return nullptr;
    case Action::SetCurrent: return "current";
    case Action::Lock: return "lock";
    case Action::Unlock: return "unlock";
    case Action::Stop: return "stop";
    case Action::Start: return "start";
    case Action::Resume: return "resume";
    }
    return nullptr;
}

const char* executionName(Execution e) {
    switch (e) {
    case Execution::Unmanaged: return "unmanaged";
    case Execution::Idle: return "idle";
    case Execution::Applying: return "applying";
    case Execution::StartUnconfirmed: return "start_unconfirmed";
    case Execution::StopUnconfirmed: return "stop_unconfirmed";
    case Execution::CannotStopQueued: return "cannot_stop_queued";
    case Execution::BleDisconnected: return "ble_disconnected";
    case Execution::StatusStale: return "status_stale";
    }
    return "unmanaged";
}

const char* actionResultName(ActionResult r) {
    switch (r) {
    case ActionResult::None: return nullptr;
    case ActionResult::Acknowledged: return "acknowledged";
    case ActionResult::Unacknowledged: return "unacknowledged";
    case ActionResult::NotSent: return "not_sent";
    }
    return nullptr;
}

ActionResult classifyReply(const String& reply, bool committed) {
    if (!committed) return ActionResult::NotSent;
    if (reply.isEmpty()) return ActionResult::Unacknowledged;
    JsonDocument d;
    if (deserializeJson(d, reply) != DeserializationError::Ok || !d.is<JsonObject>() ||
        !d["error"].isNull())
        return ActionResult::Unacknowledged;
    return ActionResult::Acknowledged;
}

}  // namespace wb_desired
