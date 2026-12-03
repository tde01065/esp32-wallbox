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

}  // namespace

void Tracker::_evaluate(uint64_t now) {
    const char* block = nullptr;
    if (!_snapshot.bleConnected) block = "ble_disconnected";
    else if (_gate.block) block = _gate.block;
    else if (!_snapshot.hasStatus) block = "status_unknown";
    else if (now > _snapshot.statusUptimeMs &&
             now - _snapshot.statusUptimeMs > _gate.maxStatusAgeMs) block = "status_stale";
    else if (_snapshot.statusStarted) block = "session_started";
    _snapshot.startBlock = block;
    _snapshot.startReady = block == nullptr;
    _snapshot.resumeState = _gate.resumeState;
    _snapshot.recoveryRequired = _gate.recoveryRequired;
}

void Tracker::refresh(const CommandGate& gate, const wb_power_boost::Sample& boost, uint64_t now) {
    const Snapshot before = _snapshot;
    _gate = gate;
    _snapshot.powerBoost = _snapshot.bleConnected ? boost : wb_power_boost::Sample();
    _evaluate(now);
    const bool boostChanged = !sameBoost(before.powerBoost, _snapshot.powerBoost);
    const bool readinessChanged = !sameText(before.startBlock, _snapshot.startBlock) ||
        !sameText(before.resumeState, _snapshot.resumeState) ||
        before.recoveryRequired != _snapshot.recoveryRequired;
    if (!boostChanged && !readinessChanged) return;
    ++_snapshot.sequence;
    _snapshot.uptimeMs = now;
    _snapshot.reason = boostChanged ? Reason::PowerBoost : Reason::Readiness;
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
    // The same decisions the BLE task applies to a fresh r_dat before a START.
    _snapshot.statusStarted = wb_stop_guard::sessionCharging(json) ||
        wb_stop_guard::decide(wb_stop_guard::Kind::Start, false, json,
                              protocol == Protocol::Zentri) != wb_stop_guard::Verdict::Send;
    _snapshot.protocol = protocol;
    const int st = _snapshot.status;
    _snapshot.plug = Plug::Unknown;
    if (protocol == Protocol::Zentri) {
        if (st == 0) _snapshot.plug = Plug::Disconnected;
        else if (st >= 1 && st <= 4) _snapshot.plug = Plug::Connected;
    } else if (protocol == Protocol::MaxPlus) {
        if (st == 0) _snapshot.plug = Plug::Disconnected;
        else if (st == 1 || st == 2 || st == 3 || st == 4 || st == 5 ||
                 st == 8 || st == 10 || st == 11 || st == 12 || st == 13 || st == 18)
            _snapshot.plug = Plug::Connected;
    }
    _evaluate(now);
}

void Tracker::lockStatus(const String& json, uint64_t now) {
    JsonDocument d;
    ++_snapshot.sequence;
    _snapshot.uptimeMs = now;
    _snapshot.lock = Lock::Unknown;
    _snapshot.hasChargerStatus = false;
    _evaluate(now);  // lock state is not a START admission input
    if (!_snapshot.bleConnected || deserializeJson(d, json) != DeserializationError::Ok ||
        !d.is<JsonObject>() || !d["error"].isNull() || !d["r"].is<JsonObjectConst>()) {
        _snapshot.reason = Reason::InvalidLock;
        return;
    }
    JsonVariantConst chargerStatus = d["r"]["charger_status"];
    if (chargerStatus.is<int>() && chargerStatus.as<int>() >= 0) {
        _snapshot.hasChargerStatus = true;
        _snapshot.chargerStatus = chargerStatus.as<int>();
        _snapshot.chargerStatusUptimeMs = now;
    }
    if (!d["r"]["lock_status"].is<int>()) {
        _snapshot.reason = Reason::InvalidLock;
        return;
    }
    const int lock = d["r"]["lock_status"].as<int>();
    if (lock != 0 && lock != 1) {
        _snapshot.reason = Reason::InvalidLock;
        return;
    }
    _snapshot.lock = lock == 1 ? Lock::Locked : Lock::Unlocked;
    _snapshot.lockUptimeMs = now;
    _snapshot.reason = Reason::LockStatus;
}

String serialize(const Snapshot& s, const char* bootId) {
    JsonDocument d;
    d["version"] = 1;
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
    case Reason::Readiness: reason = "readiness"; break;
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
    d["start_ready"] = s.startReady;
    if (s.startBlock) d["start_blocked_reason"] = s.startBlock;
    else d["start_blocked_reason"] = nullptr;
    d["resume_state"] = s.resumeState;
    d["recovery_required"] = s.recoveryRequired;
    String out;
    serializeJson(d, out);
    return out;
}

}  // namespace wb_session_observation
