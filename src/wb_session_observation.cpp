#include "wb_session_observation.h"
#include "wb_stop_guard.h"

#include <ArduinoJson.h>
#include <cmath>
#include <cstring>

namespace wb_session_observation {

namespace {

bool sameText(const char* a, const char* b) {
    return a == b || (a && b && strcmp(a, b) == 0);
}

bool sameBoost(const wb_power_boost::Sample& a, const wb_power_boost::Sample& b) {
    if (a.known() != b.known()) return false;
    return !a.known() || (a.activation == b.activation && a.limitA == b.limitA &&
                          a.uptimeMs == b.uptimeMs && a.link == b.link);
}

// Everything but the lease countdown.
bool sameControl(const Control& a, const Control& b) {
    return a.managed == b.managed && strcmp(a.controller, b.controller) == 0 &&
        strcmp(a.adoption, b.adoption) == 0 &&
        a.desiredSeq == b.desiredSeq && a.chargingAllowed == b.chargingAllowed &&
        a.currentLimitA == b.currentLimitA &&
        (a.leaseRemainingMs < 0) == (b.leaseRemainingMs < 0) &&
        (a.leaseRemainingMs == 0) == (b.leaseRemainingMs == 0) &&
        sameText(a.desiredReason, b.desiredReason) && sameText(a.execution, b.execution) &&
        sameText(a.lastAction, b.lastAction) &&
        sameText(a.lastActionResult, b.lastActionResult) &&
        a.hasLastAction == b.hasLastAction && a.lastActionUptimeMs == b.lastActionUptimeMs;
}

bool older(uint64_t now, uint64_t at, uint32_t maxAge) {
    return now > at && now - at > maxAge;
}

}  // namespace

void Tracker::_evaluate(uint64_t now) {
    Plug plug = Plug::Unknown;
    const int st = _rawPlugStatus;
    if (_snapshot.bleConnected && _snapshot.hasStatus &&
        !older(now, _snapshot.statusUptimeMs, kMaxStatusAgeMs)) {
        if (_snapshot.protocol == Protocol::Zentri) {
            if (st == 0) plug = Plug::Disconnected;
            else if (st >= 1 && st <= 4) plug = Plug::Connected;
        } else if (_snapshot.protocol == Protocol::MaxPlus) {
            if (st == 0) plug = Plug::Disconnected;
            else if (st == 1 || st == 2 || st == 3 || st == 4 || st == 5 ||
                     st == 8 || st == 10 || st == 11 || st == 12 || st == 13 || st == 18)
                plug = Plug::Connected;
            else if (st == 6 && _lockedPlugMapping && _snapshot.hasChargerStatus &&
                     !older(now, _snapshot.chargerStatusUptimeMs, kMaxChargerStatusAgeMs)) {
                if (_snapshot.chargerStatus == 19) plug = Plug::Connected;
                else if (_snapshot.chargerStatus == 6) plug = Plug::Disconnected;
            }
        }
    }
    _snapshot.plug = plug;
}

void Tracker::refresh(const Control& control, const wb_power_boost::Sample& boost, uint64_t now) {
    const Snapshot before = _snapshot;
    _snapshot.powerBoost = _snapshot.bleConnected ? boost : wb_power_boost::Sample();
    _snapshot.control = control;
    _evaluate(now);
    const bool boostChanged = !sameBoost(before.powerBoost, _snapshot.powerBoost);
    const bool controlChanged = !sameControl(before.control, _snapshot.control);
    const bool plugChanged = before.plug != _snapshot.plug;
    if (!boostChanged && !controlChanged && !plugChanged) return;
    ++_snapshot.sequence;
    _snapshot.uptimeMs = now;
    _snapshot.reason = controlChanged ? Reason::Desired
                     : boostChanged ? Reason::PowerBoost : Reason::PlugState;
}

void Tracker::link(bool connected, uint64_t now) {
    if (_snapshot.bleConnected == connected) return;
    _snapshot.bleConnected = connected;
    if (connected) ++_snapshot.linkEpoch;
    _snapshot.powerBoost = wb_power_boost::Sample();
    invalidate(connected ? Reason::BleConnected : Reason::BleDisconnected, now);
}

void Tracker::invalidate(Reason reason, uint64_t now) {
    ++_snapshot.sequence;
    _snapshot.uptimeMs = now;
    _snapshot.plug = Plug::Unknown;
    _snapshot.reason = reason;
    _snapshot.hasStatus = false;
    _snapshot.hasPower = false;
    _snapshot.hasUsid = false;
    _snapshot.hasSessionMarker = false;
    _snapshot.lock = Lock::Unknown;
    _snapshot.hasChargerStatus = false;
    _snapshot.protocol = Protocol::Unknown;
    _snapshot.hasConfiguredCurrent = false;
    for (bool& has : _snapshot.hasPhaseCurrent) has = false;
    _snapshot.statusStarted = false;
    _rawPlugStatus = -1;
    _evaluate(now);
}

void Tracker::status(const String& json, Protocol protocol, uint64_t sampledAt, uint64_t now) {
    JsonDocument d;
    if (!_snapshot.bleConnected || deserializeJson(d, json) != DeserializationError::Ok ||
        !d.is<JsonObject>() || !d["error"].isNull() || !d["r"].is<JsonObjectConst>() ||
        !d["r"]["st"].is<int>() || d["r"]["st"].as<int>() < 0) {
        invalidate(Reason::InvalidStatus, now);
        return;
    }
    JsonVariantConst power = d["r"]["cp"];
    if (!power.isUnbound() &&
        (!power.is<float>() || !std::isfinite(power.as<float>()) || power.as<float>() < 0)) {
        invalidate(Reason::InvalidStatus, now);
        return;
    }
    JsonVariantConst usid = d["r"]["usid"];
    if (!usid.isUnbound() && !usid.is<uint32_t>()) {
        invalidate(Reason::InvalidStatus, now);
        return;
    }
    ++_snapshot.sequence;
    _snapshot.uptimeMs = now;
    _snapshot.reason = Reason::Status;
    _snapshot.status = d["r"]["st"].as<int>();
    _snapshot.hasStatus = true;
    _snapshot.statusUptimeMs = sampledAt;
    _snapshot.hasPower = !power.isUnbound();
    _snapshot.powerKw = _snapshot.hasPower ? power.as<float>() : 0;
    _snapshot.hasUsid = !usid.isUnbound();
    _snapshot.usid = _snapshot.hasUsid ? usid.as<uint32_t>() : 0;
    JsonVariantConst marker = d["r"]["s"];
    _snapshot.hasSessionMarker = marker.is<uint64_t>();
    _snapshot.sessionMarker = _snapshot.hasSessionMarker ? marker.as<uint64_t>() : 0;
    // Additive fields are validated one by one: a bad value is unknown and
    // never invalidates the rest of the sample.
    JsonVariantConst current = d["r"]["cur"];
    _snapshot.hasConfiguredCurrent = current.is<uint8_t>();
    _snapshot.configuredCurrentA = _snapshot.hasConfiguredCurrent ? current.as<int>() : 0;
    static const char* const kPhases[3] = {"L1", "L2", "L3"};
    for (int i = 0; i < 3; ++i) {
        JsonVariantConst phase = d["r"][kPhases[i]];
        _snapshot.hasPhaseCurrent[i] = phase.is<uint16_t>();
        _snapshot.phaseDeciAmps[i] = _snapshot.hasPhaseCurrent[i] ? phase.as<uint16_t>() : 0;
    }
    _snapshot.statusStarted = wb_stop_guard::sessionStarted(json);
    _snapshot.protocol = protocol;
    _rawPlugStatus = _snapshot.status;
    _evaluate(now);
}

void Tracker::lockStatus(const String& json, uint64_t now) {
    JsonDocument d;
    ++_snapshot.sequence;
    _snapshot.uptimeMs = now;
    _snapshot.lock = Lock::Unknown;
    _snapshot.hasChargerStatus = false;
    _snapshot.reason = Reason::InvalidLock;
    if (!_snapshot.bleConnected || deserializeJson(d, json) != DeserializationError::Ok ||
        !d.is<JsonObject>() || !d["error"].isNull() || !d["r"].is<JsonObjectConst>()) {
        _evaluate(now);
        return;
    }
    JsonVariantConst chargerStatus = d["r"]["charger_status"];
    if (chargerStatus.is<int>() && chargerStatus.as<int>() >= 0) {
        _snapshot.hasChargerStatus = true;
        _snapshot.chargerStatus = chargerStatus.as<int>();
        _snapshot.chargerStatusUptimeMs = now;
    }
    _evaluate(now);
    JsonVariantConst lockStatus = d["r"]["lock_status"];
    if (!lockStatus.is<int>() || (lockStatus.as<int>() != 0 && lockStatus.as<int>() != 1)) return;
    _snapshot.lock = lockStatus.as<int>() == 1 ? Lock::Locked : Lock::Unlocked;
    _snapshot.lockUptimeMs = now;
    _snapshot.reason = Reason::LockStatus;
}

String serialize(const Snapshot& s, const char* bootId) {
    JsonDocument d;
    d["version"] = 2;
    d["boot_id"] = bootId;
    d["sequence"] = s.sequence;
    d["uptime_ms"] = s.uptimeMs;
    d["link_epoch"] = s.linkEpoch;
    d["ble_connected"] = s.bleConnected;
    d["plug_state"] = s.plug == Plug::Connected ? "connected"
                    : s.plug == Plug::Disconnected ? "disconnected" : "unknown";
    d["continuity"] = "unproven";
    const char* reason = "startup";
    switch (s.reason) {
    case Reason::Startup: break;
    case Reason::BleConnected: reason = "ble_connected"; break;
    case Reason::BleDisconnected: reason = "ble_disconnected"; break;
    case Reason::MqttConnected: reason = "mqtt_connected"; break;
    case Reason::InvalidStatus: reason = "invalid_status"; break;
    case Reason::Status: reason = "status"; break;
    case Reason::LockStatus: reason = "lock_status"; break;
    case Reason::InvalidLock: reason = "invalid_lock"; break;
    case Reason::Desired: reason = "desired"; break;
    case Reason::PlugState: reason = "plug_state"; break;
    case Reason::PowerBoost: reason = "power_boost"; break;
    }
    d["reason"] = reason;
    if (s.hasStatus) d["status"] = s.status;
    else d["status"] = nullptr;
    if (s.hasStatus) d["status_uptime_ms"] = s.statusUptimeMs;
    else d["status_uptime_ms"] = nullptr;
    if (s.hasPower) d["power_kw"] = s.powerKw;
    else d["power_kw"] = nullptr;
    if (s.hasUsid) d["usid"] = s.usid;
    else d["usid"] = nullptr;
    if (s.hasSessionMarker) d["s"] = s.sessionMarker;
    else d["s"] = nullptr;
    if (s.lock == Lock::Locked) d["lock_status"] = 1;
    else if (s.lock == Lock::Unlocked) d["lock_status"] = 0;
    else d["lock_status"] = nullptr;
    if (s.lock != Lock::Unknown) d["lock_uptime_ms"] = s.lockUptimeMs;
    else d["lock_uptime_ms"] = nullptr;
    if (s.hasChargerStatus) d["charger_status"] = s.chargerStatus;
    else d["charger_status"] = nullptr;
    if (s.hasChargerStatus) d["charger_status_uptime_ms"] = s.chargerStatusUptimeMs;
    else d["charger_status_uptime_ms"] = nullptr;
    d["protocol"] = s.protocol == Protocol::MaxPlus ? "max_plus"
                  : s.protocol == Protocol::Zentri ? "zentri" : "unknown";
    if (s.hasConfiguredCurrent) d["configured_current_a"] = s.configuredCurrentA;
    else d["configured_current_a"] = nullptr;
    static const char* const kPhaseFields[3] = {"charger_l1_a", "charger_l2_a", "charger_l3_a"};
    for (int i = 0; i < 3; ++i) {
        if (s.hasPhaseCurrent[i]) d[kPhaseFields[i]] = s.phaseDeciAmps[i] / 10.0;
        else d[kPhaseFields[i]] = nullptr;
    }
    const wb_power_boost::Sample& boost = s.powerBoost;
    d["power_boost_state"] = !boost.known() ? "unknown"
        : boost.activation == wb_power_boost::Activation::Enabled ? "enabled" : "disabled";
    if (boost.known()) d["power_boost_limit_a"] = boost.limitA;
    else d["power_boost_limit_a"] = nullptr;
    if (boost.known()) d["power_boost_uptime_ms"] = boost.uptimeMs;
    else d["power_boost_uptime_ms"] = nullptr;
    const Control& c = s.control;
    d["managed"] = c.managed;
    if (c.controller[0]) d["controller"] = c.controller;
    else d["controller"] = nullptr;
    d["adoption"] = c.adoption;
    d["desired_seq"] = c.desiredSeq;
    d["charging_allowed"] = c.chargingAllowed;
    if (c.currentLimitA > 0) d["current_limit_a"] = c.currentLimitA;
    else d["current_limit_a"] = nullptr;
    if (c.leaseRemainingMs >= 0) d["lease_remaining_ms"] = c.leaseRemainingMs;
    else d["lease_remaining_ms"] = nullptr;
    d["desired_reason"] = c.desiredReason;
    d["execution"] = c.execution;
    if (c.lastAction) d["last_action"] = c.lastAction;
    else d["last_action"] = nullptr;
    if (c.lastActionResult) d["last_action_result"] = c.lastActionResult;
    else d["last_action_result"] = nullptr;
    if (c.hasLastAction) d["last_action_uptime_ms"] = c.lastActionUptimeMs;
    else d["last_action_uptime_ms"] = nullptr;
    String out;
    serializeJson(d, out);
    return out;
}

}  // namespace wb_session_observation
