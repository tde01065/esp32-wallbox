#include "wb_session_observation.h"
#include <ArduinoJson.h>
#include <cassert>
#include <string>

using namespace wb_session_observation;

int main() {
    Tracker t;
    assert(t.snapshot().plug == Plug::Unknown);
    t.link(true, 10);
    auto s = t.snapshot();
    assert(s.sequence == 1 && s.linkEpoch == 1 && s.bleConnected);
    assert(s.reason == Reason::BleConnected && s.plug == Plug::Unknown);
    t.status("{\"r\":{\"st\":2,\"cp\":0,\"usid\":17}}", Protocol::MaxPlus, 20);
    s = t.snapshot();
    assert(s.sequence == 2 && s.uptimeMs == 20 && s.plug == Plug::Connected);
    assert(s.hasStatus && s.status == 2 && s.hasPower && s.powerKw == 0);
    assert(s.hasUsid && s.usid == 17);
    JsonDocument d;
    assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
    assert(d["version"] == 2 && d["boot_id"] == "boot");
    assert(d["sequence"] == 2 && d["uptime_ms"] == 20 && d["link_epoch"] == 1);
    assert(d["continuity"] == "unproven" && d["plug_state"] == "connected");
    assert(d["protocol"] == "max_plus" && d["status"] == 2 && d["usid"] == 17);
    t.invalidate(Reason::MqttConnected, 25);
    s = t.snapshot();
    assert(s.sequence == 3 && s.plug == Plug::Unknown && !s.hasStatus);
    assert(s.reason == Reason::MqttConnected && s.linkEpoch == 1);
    for (const char* bad : {"", "{}", "{\"error\":1,\"r\":{\"st\":1}}",
                            "{\"r\":{\"st\":\"1\"}}", "{\"r\":{\"st\":1,\"cp\":null}}",
                            "{\"r\":{\"st\":1,\"cp\":-1}}", "{\"r\":{\"st\":1,\"usid\":\"x\"}}"}) {
        t.status(bad, Protocol::MaxPlus, 30);
        assert(t.snapshot().plug == Plug::Unknown && t.snapshot().reason == Reason::InvalidStatus);
    }
    for (int st : {6, 7, 9, 14, 15, 16, 17, 19, 20}) {
        const std::string input = "{\"r\":{\"st\":" + std::to_string(st) + "}}";
        t.status(input.c_str(), Protocol::MaxPlus, 40);
        assert(t.snapshot().plug == Plug::Unknown);
    }
    t.status("{\"r\":{\"st\":0}}", Protocol::MaxPlus, 50);
    assert(t.snapshot().plug == Plug::Disconnected);
    t.status("{\"r\":{\"st\":2}}", Protocol::Zentri, 51);
    assert(t.snapshot().plug == Plug::Connected);
    t.status("{\"r\":{\"st\":2}}", Protocol::Unknown, 52);
    assert(t.snapshot().plug == Plug::Unknown && t.snapshot().hasStatus);
    t.link(false, 60);
    s = t.snapshot();
    assert(s.plug == Plug::Unknown && !s.bleConnected && !s.hasStatus);
    t.status("{\"r\":{\"st\":1}}", Protocol::MaxPlus, 61);
    assert(t.snapshot().plug == Plug::Unknown);
    t.link(true, 70);
    assert(t.snapshot().linkEpoch == 2 && t.snapshot().plug == Plug::Unknown);
    t.status("{\"r\":{\"st\":5}}", Protocol::MaxPlus, 4294967300ULL);
    s = t.snapshot();
    assert(s.plug == Plug::Connected && s.uptimeMs == 4294967300ULL);
    assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
    assert(d["uptime_ms"].as<uint64_t>() == 4294967300ULL);

    t.status("{\"r\":{\"st\":4,\"s\":1795971441,\"usid\":1}}", Protocol::MaxPlus, 100);
    t.lockStatus("{\"r\":{\"lock_status\":1}}", 101);
    s = t.snapshot();
    assert(s.hasSessionMarker && s.sessionMarker == 1795971441);
    assert(s.lock == Lock::Locked && s.statusUptimeMs == 100 && s.lockUptimeMs == 101);
    assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
    assert(d["s"].as<uint64_t>() == 1795971441);
    assert(d["lock_status"] == 1 && d["reason"] == "lock_status");
    assert(d["status_uptime_ms"] == 100 && d["lock_uptime_ms"] == 101);
    t.status("{\"r\":{\"st\":0,\"s\":0,\"usid\":1}}", Protocol::MaxPlus, 102);
    s = t.snapshot();
    assert(s.hasSessionMarker && s.sessionMarker == 0 && s.usid == 1);
    assert(s.statusUptimeMs == 102 && s.lockUptimeMs == 101);
    t.status("{\"r\":{\"st\":1,\"s\":1796118806,\"usid\":1}}", Protocol::MaxPlus, 103);
    assert(t.snapshot().sessionMarker == 1796118806 && t.snapshot().usid == 1);
    for (const char* marker : {"null", "\"1\"", "-1", "1.5", "true", "[]", "{}"}) {
        const std::string input = std::string("{\"r\":{\"st\":1,\"s\":") + marker + "}}";
        t.status(input.c_str(), Protocol::MaxPlus, 104);
        assert(t.snapshot().hasStatus && !t.snapshot().hasSessionMarker);
        assert(deserializeJson(d, serialize(t.snapshot(), "boot")).code() == DeserializationError::Ok);
        assert(d["s"].isNull());
    }
    t.lockStatus("{\"r\":{\"lock_status\":0}}", 105);
    assert(t.snapshot().lock == Lock::Unlocked && t.snapshot().lockUptimeMs == 105);
    for (const char* bad : {"", "{}", "{\"error\":1,\"r\":{\"lock_status\":1}}",
                            "{\"r\":{\"lock_status\":null}}", "{\"r\":{\"lock_status\":\"1\"}}",
                            "{\"r\":{\"lock_status\":true}}", "{\"r\":{\"lock_status\":2}}"}) {
        t.lockStatus(bad, 106);
        s = t.snapshot();
        assert(s.lock == Lock::Unknown && s.reason == Reason::InvalidLock && s.hasStatus);
        assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
        assert(d["lock_status"].isNull() && d["lock_uptime_ms"].isNull());
    }
    t.lockStatus("{\"r\":{\"lock_status\":1}}", 107);
    t.invalidate(Reason::MqttConnected, 108);
    s = t.snapshot();
    assert(s.lock == Lock::Unknown && !s.hasSessionMarker && !s.hasStatus);
    assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
    assert(d["status_uptime_ms"].isNull() && d["lock_uptime_ms"].isNull());
    t.lockStatus("{\"r\":{\"lock_status\":1}}", 109);
    t.link(false, 110);
    assert(t.snapshot().lock == Lock::Unknown && !t.snapshot().hasSessionMarker);
    t.lockStatus("{\"r\":{\"lock_status\":1}}", 111);
    assert(t.snapshot().lock == Lock::Unknown);
    t.link(true, 112);
    t.status("{\"r\":{\"st\":6,\"s\":42}}", Protocol::MaxPlus, 113);
    assert(t.snapshot().lock == Lock::Unknown && t.snapshot().plug == Plug::Unknown);

    // Actual locked MAX Pro samples: a session marker is not a plug prerequisite.
    t.status("{\"r\":{\"st\":6,\"s\":0,\"usid\":1}}", Protocol::MaxPlus, 120);
    t.lockStatus("{\"r\":{\"lock_status\":1,\"charger_status\":19}}", 121);
    s = t.snapshot();
    assert(s.plug == Plug::Unknown && s.sessionMarker == 0 && s.usid == 1);
    assert(s.lock == Lock::Locked && s.hasChargerStatus && s.chargerStatus == 19);
    assert(s.statusUptimeMs == 120 && s.lockUptimeMs == 121 && s.chargerStatusUptimeMs == 121);
    assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
    assert(d["charger_status"] == 19 && d["charger_status_uptime_ms"] == 121);
    t.lockStatus("{\"r\":{\"lock_status\":1,\"charger_status\":6}}", 122);
    s = t.snapshot();
    assert(s.lock == Lock::Locked && s.chargerStatus == 6 && s.chargerStatusUptimeMs == 122);
    assert(s.statusUptimeMs == 120 && s.sessionMarker == 0);
    t.status("{\"r\":{\"st\":1,\"s\":1796118806,\"usid\":1}}", Protocol::MaxPlus, 123);
    assert(t.snapshot().chargerStatusUptimeMs == 122 && t.snapshot().sessionMarker == 1796118806);
    // Partial fields are independent; invalid samples never retain prior values.
    t.lockStatus("{\"r\":{\"lock_status\":\"1\",\"charger_status\":19}}", 124);
    s = t.snapshot();
    assert(s.lock == Lock::Unknown && s.reason == Reason::InvalidLock);
    assert(s.hasChargerStatus && s.chargerStatus == 19 && s.chargerStatusUptimeMs == 124);
    for (const char* value : {"null", "\"19\"", "-1", "1.5", "true", "[]", "{}"}) {
        const std::string input = std::string("{\"r\":{\"lock_status\":1,\"charger_status\":") + value + "}}";
        t.lockStatus(input.c_str(), 125);
        s = t.snapshot();
        assert(s.lock == Lock::Locked && !s.hasChargerStatus && s.lockUptimeMs == 125);
        assert(deserializeJson(d, serialize(s, "boot")).code() == DeserializationError::Ok);
        assert(d["charger_status"].isNull() && d["charger_status_uptime_ms"].isNull());
    }
    t.lockStatus("{\"r\":{\"lock_status\":1}}", 126);
    assert(!t.snapshot().hasChargerStatus);
    t.lockStatus("{\"r\":{\"charger_status\":0}}", 127);
    assert(t.snapshot().lock == Lock::Unknown && t.snapshot().hasChargerStatus && t.snapshot().chargerStatus == 0);
    t.lockStatus("{\"error\":1,\"r\":{\"lock_status\":1,\"charger_status\":19}}", 128);
    assert(t.snapshot().lock == Lock::Unknown && !t.snapshot().hasChargerStatus);
    t.lockStatus("{\"r\":{\"lock_status\":1,\"charger_status\":19}}", 129);
    t.invalidate(Reason::MqttConnected, 130);
    assert(!t.snapshot().hasChargerStatus && t.snapshot().lock == Lock::Unknown);
    t.lockStatus("{\"r\":{\"lock_status\":1,\"charger_status\":19}}", 131);
    t.link(false, 132);
    assert(!t.snapshot().hasChargerStatus && t.snapshot().lock == Lock::Unknown);
    t.lockStatus("{\"r\":{\"lock_status\":1,\"charger_status\":19}}", 133);
    assert(!t.snapshot().hasChargerStatus);

    // Phase currents: from the same r_dat sample, deci-amps / 10, null if absent/invalid.
    Tracker p;
    assert(deserializeJson(d, serialize(p.snapshot(), "boot")).code() == DeserializationError::Ok);
    assert(d["charger_l1_a"].isNull() && d["charger_l2_a"].isNull() && d["charger_l3_a"].isNull());
    p.link(true, 200);
    p.status("{\"r\":{\"st\":1,\"cp\":7.4,\"L1\":163,\"L2\":0,\"L3\":\"x\"}}",
             Protocol::MaxPlus, 201);
    s = p.snapshot();
    assert(s.hasStatus && s.statusUptimeMs == 201 && s.phaseDeciAmps[0] == 163);
    const std::string phases = serialize(s, "boot").c_str();
    assert(phases.find("\"charger_l1_a\":16.3,") != std::string::npos);
    assert(phases.find("\"charger_l2_a\":0,") != std::string::npos);
    assert(phases.find("\"charger_l3_a\":null") != std::string::npos);   // invalid phase only
    p.status("{\"r\":{\"st\":1,\"L1\":-1}}", Protocol::MaxPlus, 202);
    assert(p.snapshot().hasStatus && !p.snapshot().hasPhaseCurrent[0] &&
           !p.snapshot().hasPhaseCurrent[1] && !p.snapshot().hasPhaseCurrent[2]);
    for (const char* clear : {"mqtt", "bad", "link"}) {
        p.status("{\"r\":{\"st\":1,\"L1\":160,\"L2\":161,\"L3\":65535}}",
                 Protocol::MaxPlus, 203);
        assert(std::string(serialize(p.snapshot(), "boot").c_str()).find("\"charger_l3_a\":6553.5,") !=
               std::string::npos);
        if (clear[0] == 'm') p.invalidate(Reason::MqttConnected, 204);
        else if (clear[0] == 'b') p.status("{}", Protocol::MaxPlus, 204);
        else p.link(false, 204);
        assert(deserializeJson(d, serialize(p.snapshot(), "boot")).code() == DeserializationError::Ok);
        assert(d["charger_l1_a"].isNull() && d["charger_l2_a"].isNull() && d["charger_l3_a"].isNull());
        if (clear[0] == 'l') p.link(true, 205);
    }
}
