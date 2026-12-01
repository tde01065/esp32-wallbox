#include "wb_session_observation.h"
#include <ArduinoJson.h>
#include <cassert>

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
    assert(d["version"] == 1 && d["boot_id"] == "boot");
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
}
