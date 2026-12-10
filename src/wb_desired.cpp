// See wb_desired.h and docs/desired-state-contract.md.
#include "wb_desired.h"

#include <ArduinoJson.h>
#include <stdio.h>
#include <string.h>

namespace wb_desired {

namespace {

bool lowerHex(const char* c, size_t lo, size_t hi) {
    if (!c) return false;
    const size_t n = strlen(c);
    if (n < lo || n > hi) return false;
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

void newEpoch(State& s, uint32_t random) {
    char next[kAdoptionLen + 1];
    snprintf(next, sizeof(next), "%08x", (unsigned)random);
    if (strcmp(next, s.adoption) == 0) snprintf(next, sizeof(next), "%08x", (unsigned)(random + 1));
    memcpy(s.adoption, next, sizeof(next));
}

void copyText(char* dst, const char* src, size_t max) {
    strncpy(dst, src, max);
    dst[max] = '\0';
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
    if (!controller.is<const char*>() || !lowerHex(controller.as<const char*>(), 8, kControllerMax))
        return false;
    JsonVariantConst adoption = d["adoption"];
    const bool hasAdoption = !adoption.isNull();
    if (hasAdoption && (!adoption.is<const char*>() ||
                        !lowerHex(adoption.as<const char*>(), kAdoptionLen, kAdoptionLen)))
        return false;
    int seq = 0;
    if (!intIn(d["seq"], 1, INT32_MAX, seq)) return false;
    if (!d["managed"].is<bool>()) return false;
    Message m;
    strncpy(m.controller, controller.as<const char*>(), kControllerMax);
    if (hasAdoption) copyText(m.adoption, adoption.as<const char*>(), kAdoptionLen);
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

State boot(bool persistedManaged, uint32_t random) {
    State s;
    s.managed = persistedManaged;
    newEpoch(s, random);
    return s;
}

bool expireLease(State& s, uint64_t nowMs, uint32_t random) {
    if (!s.managed || s.kind != Kind::Allow || nowMs < s.leaseUntilMs) return false;
    s.controller[0] = '\0';
    s.seq = 0;
    s.kind = Kind::None;
    s.currentA = 0;
    s.leaseUntilMs = 0;
    s.leaseExpired = true;
    newEpoch(s, random);
    return true;
}

Outcome accept(State& s, const Message& m, uint64_t nowMs, uint32_t random) {
    Outcome o;
    // Expiry is enforced at arrival too, not only by the periodic tick.
    expireLease(s, nowMs, random);
    if (m.kind != Kind::None) {
        const bool epoch = m.adoption[0] && strcmp(m.adoption, s.adoption) == 0;
        const bool same = s.controller[0] && strcmp(s.controller, m.controller) == 0;
        o.result = Result::Accepted;
        o.reason = Reason::None;
        if (m.kind == Kind::Deny) {
            // Taking permission away is always safe: every deny revokes.
            if (s.kind == Kind::Allow) s.kind = Kind::Deny;
            s.currentA = 0;
            s.leaseUntilMs = 0;
            if (!epoch) {
                o.result = Result::Ignored;
                o.reason = Reason::AdoptionMismatch;
            } else if (!same) {
                // Adoption: only with the epoch the gateway currently publishes.
                copyText(s.controller, m.controller, kControllerMax);
                s.managed = true;
                s.released = false;
                s.leaseExpired = false;
                newEpoch(s, random);
            } else if (m.seq <= s.seq) {
                o.result = Result::Ignored;
                o.reason = Reason::Stale;
            }
            if (o.result == Result::Accepted) {
                s.seq = m.seq;
                s.kind = Kind::Deny;
                s.releasing = false;
            }
        } else if (!same) {
            o.result = Result::Rejected;
            o.reason = Reason::ControllerMismatch;
        } else if (!epoch) {
            o.result = Result::Rejected;
            o.reason = Reason::AdoptionMismatch;
        } else if (m.seq <= s.seq) {
            o.result = Result::Ignored;
            o.reason = Reason::Stale;
        } else {
            s.seq = m.seq;
            s.kind = m.kind;
            s.releasing = m.kind == Kind::Release;
            s.currentA = m.kind == Kind::Allow ? m.currentA : 0;
            s.leaseUntilMs = m.kind == Kind::Allow ? nowMs + static_cast<uint64_t>(m.leaseS) * 1000 : 0;
        }
    }
    memcpy(o.adoption, s.adoption, sizeof(o.adoption));
    return o;
}

void completeRelease(State& s, uint32_t random) {
    State next;
    next.released = true;
    memcpy(next.adoption, s.adoption, sizeof(next.adoption));
    newEpoch(next, random);
    s = next;
}

Permission permission(const State& s, uint64_t nowMs) {
    Permission p;
    if (!s.managed) {
        if (s.released) p.reason = DesiredReason::Released;
        return p;
    }
    if (s.releasing) {
        p.reason = DesiredReason::Releasing;
    } else if (!s.controller[0]) {
        p.reason = s.leaseExpired ? DesiredReason::LeaseExpired : DesiredReason::NoController;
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
    d["adoption"] = o.adoption;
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
    case Reason::AdoptionMismatch: return "adoption_mismatch";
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
    case DesiredReason::Releasing: return "releasing";
    case DesiredReason::Released: return "released";
    }
    return "unmanaged";
}

bool queuedStatus(int st) {
    return st == 3 || st == 8 || st == 10 || st == 18;
}

void observe(Memory& m, const Observation& obs) {
    if (!obs.bleConnected || !obs.hasStatus) return;
    if (m.stopValid && obs.statusAtMs > m.stopAt) {
        // Stopped: confirmed. Still started on a sample taken after the
        // settle window: the STOP did not take effect, and a STOP to this
        // started session pauses it, so it may be written once more.
        if (!obs.started || obs.statusAtMs - m.stopAt >= kToggleSettleMs) m.stopValid = false;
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
    // A START/resume may still take effect until a sample after the window.
    const bool startPending = m.startValid && obs.statusAtMs < m.startAt + kToggleSettleMs;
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
        else if (startPending) d.execution = Execution::StartUnconfirmed;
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
    // Only a readback taken after the last current write is evidence.
    const bool currentObserved = obs.hasCurrent && obs.currentA == p.currentA &&
        (!m.currentValid || obs.statusAtMs > m.currentAt);
    if (!currentObserved) {
        d.execution = Execution::CurrentUnconfirmed;
        const bool written = m.currentValid && m.currentWrittenA == p.currentA;
        if (!written || nowMs - m.currentAt >= kCurrentRetryMs) d.action = Action::SetCurrent;
        return d;
    }
    if (locked) {
        if (lockDue) d.action = Action::Unlock;
        return d;
    }
    if (obs.status == 4 && !obs.started) {
        if (startPending) d.execution = Execution::StartUnconfirmed;
        else d.action = obs.overridePaused ? Action::Resume : Action::Start;
        return d;
    }
    d.execution = startPending && !obs.started ? Execution::StartUnconfirmed : Execution::Idle;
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
    case Execution::CurrentUnconfirmed: return "current_unconfirmed";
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
