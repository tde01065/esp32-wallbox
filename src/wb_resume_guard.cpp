#include "wb_resume_guard.h"
#include "wb_stop_guard.h"

#include <ArduinoJson.h>
#include <cstring>

namespace wb_resume_guard {

static int settledStatus(const String& status, bool legacy = false) {
    if (!legacy && !wb_stop_guard::sessionNotStarted(status)) return -1;
    JsonDocument d;
    if (deserializeJson(d, status) != DeserializationError::Ok) return -1;
    if (!d.is<JsonObject>() || !d["error"].isNull() ||
        !d["r"].is<JsonObjectConst>() || !d["r"]["st"].is<int>()) return -1;
    const JsonVariantConst power = d["r"]["cp"];
    if (!power.is<float>() || power.as<float>() != 0.0f) return -1;
    const int st = d["r"]["st"].as<int>();
    return st == 0 || st == (legacy ? 2 : 4) ? st : -1;
}

bool isSettled(const String& status) {
    return settledStatus(status) >= 0;
}

bool isResumeCommand(const char* met, const char* par) {
    if (!met || strcmp(met, "s_cmode") != 0 || !par) return false;
    JsonDocument d;
    return deserializeJson(d, par) == DeserializationError::Ok
        && d["mode"].is<int>() && d["mode"].as<int>() == 0;
}

bool commandAccepted(const String& reply) {
    JsonDocument d;
    if (deserializeJson(d, reply) != DeserializationError::Ok || !d.is<JsonObject>())
        return false;
    const JsonVariantConst result = d["r"];
    return d["error"].isNull() && !result.isUnbound();
}

bool Guard::blocksStart() const {
    const State s = state();
    return recoveryRequired() || (s != State::Idle && s != State::Charging);
}

Guard::StartAction Guard::startAction(bool overrideActive) const {
    if (blocksStart() || state() == State::Charging) return StartAction::Block;
    return overrideActive ? StartAction::Resume : StartAction::Start;
}

bool Guard::begin(uint32_t now, bool policyResume) {
    if (blocksStart() || state() == State::Charging) return false;
    _since = now;
    _settledSamples = 0;
    _policyResume = policyResume;
    _acknowledged = false;
    _policyCleared = false;
    _policySamples = 0;
    _chargingVerified = false;
    _state = State::Pending;
    return true;
}

void Guard::cancelBeforeSend() {
    // Called only when this operation has not written a positive command.
    if (state() == State::Pending) _state = State::Idle;
}

bool Guard::complete(const String& reply) {
    _acknowledged = commandAccepted(reply);
    if (_acknowledged) return true;
    // An empty/invalid reply may mean the write applied but its ACK was lost.
    // Even an explicit rejection must not turn a repeated ON into a toggle.
    _state = State::Failed;
    return false;
}

void Guard::stopAdmitted() {
    // Called under the dispatch/admission lock, including for duplicate STOPs.
    if (_earlierStartUnresolved.load()) _delayedStartRecovery = true;
}

void Guard::requestStop(uint32_t now) {
    const bool activePolicy = state() == State::Charging && _policyResume;
    if ((!blocksStart() && !activePolicy) || stopPending() ||
        state() == State::Stopping || state() == State::StopFailed ||
        state() == State::RecoveryRequired) return;
    _since = now;
    _state = State::StopPending;
}

bool Guard::stopPending() const {
    const State s = state();
    return s == State::StopPending || s == State::StopUnresolved;
}

void Guard::stopped(const String& reply, uint32_t now) {
    _since = now;
    _settledSamples = 0;
    _state = commandAccepted(reply) ? State::Stopping : State::StopFailed;
}

void Guard::stopUnsent(uint32_t now) {
    _since = now;
    _settledSamples = 0;
    _state = State::StopUnsent;
}

void Guard::stopUnconfirmed(uint32_t now) {
    _since = now;
    _settledSamples = 0;
    _state = State::StopFailed;
}

bool Guard::reconcile(const String& fresh, uint32_t now) {
    const State s = state();
    if (s != State::Failed && s != State::Unresolved &&
        s != State::StopUnresolved && s != State::StopUnsent && s != State::StopFailed &&
        s != State::RecoveryRequired) return false;
    const int st = settledStatus(fresh);
    if (st < 0) return false;
    _recoveryFrom = s;
    _settledStatus = st;
    _settledSamples = 1;
    _since = now;
    _state = State::Reconciling;
    return true;
}

bool Guard::observe(const String& status, bool legacy) {
    if (state() == State::Reconciling) {
        if (settledStatus(status) == _settledStatus) {
            // Only explicit operator reconciliation can release the race latch.
            _earlierStartUnresolved = false;
            _delayedStartRecovery = false;
            _state = State::Idle;
            _settledSamples = 0;
            return false;
        }
        // Any invalid, changed or active reading revokes the operator's
        // reconciliation attempt, without discarding a retained stop intent.
        revokeReconciliation();
    }
    if (stopPending()) return !legacy && wb_stop_guard::sessionStarted(status);
    const State s = state();
    // After this START was physically verified, PolicyWaiting keeps counting
    // settled samples so a later override reading can resolve it (M3-F09).
    const bool verifiedWait = s == State::PolicyWaiting && _chargingVerified &&
        !wb_stop_guard::sessionCharging(status);
    if (s == State::Stopping || s == State::Charging || verifiedWait) {
        const int st = settledStatus(status, legacy);
        if (st >= 0) {
            if (st != _settledStatus) _settledSamples = 0;
            if (_settledSamples < 2) ++_settledSamples;
            _settledStatus = st;
            if (_settledSamples >= 2) {
                _state = recoveryRequired() ? State::RecoveryRequired
                    : s != State::Stopping && _policyCleared ? State::PolicyWaiting : State::Idle;
                if (_state != State::PolicyWaiting) _settledSamples = 0;
            }
        } else {
            _settledSamples = 0;
        }
    } else if (s == State::Pending || s == State::Unresolved || s == State::Failed ||
               s == State::PolicyWaiting) {
        if (wb_stop_guard::sessionCharging(status)) {
            if (!recoveryRequired()) _earlierStartUnresolved = false;
            _chargingVerified = true;
            _settledSamples = 0;
            _state = State::Charging;
        }
    }
    return false;
}

bool Guard::observePolicy(const String& fresh) {
    const State s = state();
    if (recoveryRequired() || !_policyResume || !_acknowledged ||
        (s != State::Pending && s != State::Unresolved &&
         s != State::PolicyWaiting && s != State::Charging)) return false;
    JsonDocument d;
    const bool valid = deserializeJson(d, fresh) == DeserializationError::Ok &&
        d.is<JsonObject>() && d["error"].isNull() &&
        d["r"].is<JsonObjectConst>() && d["r"]["control_mode"].is<int>();
    const int mode = valid ? d["r"]["control_mode"].as<int>() : -1;
    if (mode != 0) {
        _policySamples = 0;
        // Missing data cannot undo a confirmed outcome. A fresh explicit
        // override can: do not claim the charger is still under policy.
        if (mode != 1 || !_policyCleared) return false;
        _policyCleared = false;
        if (s != State::PolicyWaiting) return true;
        // An unverified START stays unresolved. A verified one that has since
        // settled stopped is resolved: the policy is no longer holding it and
        // the charger is not charging. Without that settled evidence, wait
        // for fresh settled samples in observe(); time alone never resolves.
        if (!_chargingVerified) {
            _state = State::Unresolved;
        } else if (_settledSamples >= 2) {
            _state = State::Idle;
            _settledSamples = 0;
        }
        return true;
    }
    if (_policyCleared) return false;
    if (++_policySamples < 2) return false;
    _policyCleared = true;
    if (s != State::Charging) _state = State::PolicyWaiting;
    return true;
}

void Guard::revokeReconciliation() {
    if (state() != State::Reconciling) return;
    _state = _recoveryFrom;
    _settledSamples = 0;
}

void Guard::tick(uint32_t now) {
    if (now - _since < kUnresolvedMs) return;
    switch (state()) {
    case State::Pending: _state = State::Unresolved; break;
    case State::StopPending: _state = State::StopUnresolved; break;
    case State::Stopping: _state = State::StopFailed; break;
    case State::Reconciling: revokeReconciliation(); break;
    default: break;
    }
}

const char* Guard::name() const {
    switch (state()) {
    case State::Idle: return "idle";
    case State::Pending: return "pending";
    case State::Unresolved: return "unresolved";
    case State::Failed: return "failed";
    case State::Charging: return "charging";
    case State::StopPending: return "stop-pending";
    case State::StopUnresolved: return "stop-unresolved";
    case State::StopUnsent: return "stop-unsent";
    case State::Stopping: return "stopping";
    case State::StopFailed: return "stop-failed";
    case State::Reconciling: return "reconciling";
    case State::PolicyWaiting: return "policy-waiting";
    case State::RecoveryRequired: return "recovery-required";
    }
    return "unresolved";
}

const char* Guard::acceptedReply() {
    return "{\"r\":null,\"status\":\"accepted\",\"resume\":\"pending\","
           "\"policy\":\"unconfirmed\",\"charging\":\"pending\"}";
}

const char* Guard::reply() const {
    switch (state()) {
    case State::Idle: return "{\"r\":null,\"status\":\"ok\",\"resume\":\"idle\"}";
    case State::Charging:
        return _policyCleared
            ? "{\"r\":null,\"status\":\"ok\",\"resume\":\"charging\","
              "\"policy\":\"confirmed\",\"charging\":\"confirmed\"}"
            : "{\"r\":null,\"status\":\"ok\",\"resume\":\"charging\","
              "\"policy\":\"unconfirmed\",\"charging\":\"confirmed\"}";
    case State::PolicyWaiting:
        return _policyCleared
            ? "{\"r\":null,\"status\":\"ok\",\"resume\":\"policy-waiting\","
              "\"policy\":\"confirmed\",\"charging\":\"pending\"}"
            : "{\"r\":null,\"status\":\"ok\",\"resume\":\"policy-waiting\","
              "\"policy\":\"unconfirmed\",\"charging\":\"pending\"}";
    case State::Pending: return "{\"r\":null,\"status\":\"pending\",\"resume\":\"pending\"}";
    case State::StopPending:
        return recoveryRequired()
            ? "{\"r\":null,\"status\":\"pending\",\"resume\":\"stop-pending\",\"stop\":\"requested\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}"
            : "{\"r\":null,\"status\":\"pending\",\"resume\":\"stop-pending\"}";
    case State::StopUnsent:
        return recoveryRequired()
            ? "{\"error\":{\"code\":-1,\"message\":\"stop not sent; intent retained\"},\"resume\":\"stop-unsent\",\"stop\":\"not-submitted\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}"
            : "{\"error\":{\"code\":-1,\"message\":\"stop not sent; intent retained until reconnect or explicit retry\"},\"resume\":\"stop-unsent\"}";
    case State::Stopping:
        return recoveryRequired()
            ? "{\"r\":null,\"status\":\"pending\",\"resume\":\"stopping\",\"stop\":\"submitted\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}"
            : "{\"r\":null,\"status\":\"pending\",\"resume\":\"stopping\"}";
    case State::RecoveryRequired:
        return "{\"error\":{\"code\":-1,\"message\":\"earlier committed start may still take effect; operator recovery required\"},\"resume\":\"recovery-required\",\"stop\":\"observed-stopped\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}";
    case State::Reconciling:
        return recoveryRequired()
            ? "{\"r\":null,\"status\":\"pending\",\"resume\":\"reconciling\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}"
            : "{\"r\":null,\"status\":\"pending\",\"resume\":\"reconciling\"}";
    case State::Unresolved:
        if (_policyResume)
            return "{\"error\":{\"code\":-1,\"message\":\"resume policy unconfirmed; start toggle blocked\"},\"resume\":\"unresolved\"}";
        return "{\"error\":{\"code\":-1,\"message\":\"resume unresolved; start toggle blocked\"},\"resume\":\"unresolved\"}";
    case State::Failed:
        return "{\"error\":{\"code\":-1,\"message\":\"resume failed or unacknowledged; start toggle blocked\"},\"resume\":\"failed\"}";
    case State::StopUnresolved:
        return recoveryRequired()
            ? "{\"error\":{\"code\":-1,\"message\":\"stop still pending; earlier start unresolved\"},\"resume\":\"stop-unresolved\",\"stop\":\"requested\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}"
            : "{\"error\":{\"code\":-1,\"message\":\"resume unresolved; stop still pending\"},\"resume\":\"stop-unresolved\"}";
    case State::StopFailed:
        return recoveryRequired()
            ? "{\"error\":{\"code\":-1,\"message\":\"stop failed or unconfirmed; earlier start unresolved\"},\"resume\":\"stop-failed\",\"earlier_start\":\"unresolved\",\"recovery\":\"required\"}"
            : "{\"error\":{\"code\":-1,\"message\":\"stop failed or unconfirmed; start toggle blocked\"},\"resume\":\"stop-failed\"}";
    }
    return "{\"error\":{\"code\":-1,\"message\":\"resume state invalid\"}}";
}

}  // namespace wb_resume_guard
