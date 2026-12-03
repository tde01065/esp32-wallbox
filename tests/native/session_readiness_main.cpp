// Offline scenarios for the observation, START readiness and command results.
// Production admission, guards, Power Boost and observation glue are compiled
// unchanged; only the BLE transport and clock are faked. Charger replies are
// SIMULATED and do not prove charger behaviour.
#include "wb_ble.h"
#include "wb_log.h"
#include "wb_charging_command.h"

#include <ArduinoJson.h>
#include <cassert>
#include <cfloat>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>

WallboxBLE wallboxBLE;
NativeLog Log;
uint64_t nativeNow = 1000;

namespace {
using State = wb_resume_guard::Guard::State;
namespace obs = wb_session_observation;

const char* ack = "{\"r\":null}";
const char* paused = "{\"r\":{\"st\":4,\"cp\":0,\"cur\":10,\"L1\":0,\"L2\":0,\"L3\":0}}";
const char* waiting = "{\"r\":{\"st\":2,\"cp\":0,\"cur\":10}}";
const char* charging = "{\"r\":{\"st\":1,\"cp\":2.46,\"cur\":10,\"L1\":104,\"L2\":3,\"L3\":0}}";
const char* automatic = "{\"r\":{\"control_mode\":0}}";
const char* overridden = "{\"r\":{\"control_mode\":1}}";

struct Seen {
    JsonDocument d;
    String raw;
    bool ready() const { return d["start_ready"].as<bool>(); }
    bool blocked(const char* reason) const {
        return !ready() && d["start_blocked_reason"] == reason;
    }
    uint64_t sequence() const { return d["sequence"].as<uint64_t>(); }
};

// What main.cpp publishes: a refreshed copy, serialized.
Seen publish(WallboxBLE& ble) {
    obs::Snapshot s;
    assert(ble.copySessionObservation(s));
    Seen seen;
    seen.raw = obs::serialize(s, "boot");
    assert(deserializeJson(seen.d, seen.raw) == DeserializationError::Ok);
    return seen;
}

// The production _pollStatus order: guard first, then the observation, stamped
// with the receipt time.
void poll(WallboxBLE& ble, const char* status) {
    const uint64_t receivedAt = nativeNow;
    ble._observeResume(status);
    ble._observeSessionLink();
    if (ble._chargeTransportConnected()) ble._observeSessionStatus(status, receivedAt);
}

void disconnect(WallboxBLE& ble) {
    ble.connected = false;
    ble._invalidateChargeRequestsOnDisconnect();
    ble._observeSessionLink();
}

void reconnect(WallboxBLE& ble) {
    ++ble._bleLinkSerial;
    ble.connected = true;
    ble._chargeLinkInvalidated = false;
    ble._chargeReconnected();
    ble._observeSessionLink();
}

void linkUp(WallboxBLE& ble) { ble._observeSessionLink(); }

// Queue admission agrees with the published advice.
bool admissionBlocksStart(WallboxBLE& ble) {
    assert(ble.enqueueRequest("w_cha", "1"));
    const bool blocked = ble.queue.back().blockedPositive;
    ble.queue.pop_back();
    return blocked;
}

void sources() {
    WallboxBLE ble;
    linkUp(ble);
    // r_dat L1-L3 are deci-amps. Meter-style keys must never be used.
    poll(ble, "{\"r\":{\"st\":1,\"cp\":3.1,\"cur\":16,\"L1\":132,\"L2\":0,\"L3\":7,"
              "\"c1\":999,\"c2\":999,\"c3\":999}}");
    Seen seen = publish(ble);
    assert(seen.d["configured_current_a"] == 16);
    assert(seen.raw.find("\"charger_l1_a\":13.2,") != String::npos);
    assert(seen.raw.find("\"charger_l2_a\":0,") != String::npos);
    assert(seen.raw.find("\"charger_l3_a\":0.7,") != String::npos);
    assert(seen.d["status_uptime_ms"].as<uint64_t>() == nativeNow);

    // Missing stays unknown, never zero.
    poll(ble, "{\"r\":{\"st\":4}}");
    seen = publish(ble);
    for (const char* key : {"configured_current_a", "charger_l1_a", "charger_l2_a",
                            "charger_l3_a", "power_kw"})
        assert(seen.d[key].isNull());
    assert(seen.d["status"] == 4);

    // A malformed additive value is unknown on its own; the sample survives.
    for (const char* bad : {"null", "\"16\"", "-1", "1.5", "true", "[]", "{}", "65536"}) {
        const std::string input = std::string("{\"r\":{\"st\":4,\"cp\":0,\"cur\":") + bad +
            ",\"L1\":" + bad + ",\"L2\":50,\"L3\":" + bad + "}}";
        poll(ble, input.c_str());
        seen = publish(ble);
        assert(seen.d["status"] == 4 && seen.d["power_kw"] == 0);
        assert(seen.d["configured_current_a"].isNull());
        assert(seen.d["charger_l1_a"].isNull() && seen.d["charger_l3_a"].isNull());
        assert(seen.d["charger_l2_a"] == 5.0);
    }

    // An unusable r_dat clears every field from that source.
    poll(ble, charging);
    poll(ble, "{\"error\":1}");
    seen = publish(ble);
    for (const char* key : {"status", "status_uptime_ms", "configured_current_a",
                            "charger_l1_a", "charger_l2_a", "charger_l3_a"})
        assert(seen.d[key].isNull());
    assert(seen.blocked("status_unknown"));
}

void publicationDoesNotRefresh() {
    WallboxBLE ble;
    linkUp(ble);
    const uint64_t receivedAt = nativeNow;
    nativeNow += 700;  // later work in the same poll
    ble._observeSessionStatus(paused, receivedAt);
    ble._observeSessionLock("{\"r\":{\"lock_status\":1,\"charger_status\":19}}");
    const Seen first = publish(ble);
    assert(first.d["status_uptime_ms"].as<uint64_t>() == receivedAt);
    assert(first.d["lock_uptime_ms"].as<uint64_t>() == nativeNow);
    assert(first.ready());

    nativeNow += 20000;
    Seen again = publish(ble);
    assert(again.sequence() == first.sequence() && again.raw == first.raw);

    // Ageing evidence is announced without touching its timestamps.
    nativeNow = receivedAt + 30001;
    again = publish(ble);
    assert(again.blocked("status_stale") && again.sequence() > first.sequence());
    assert(again.d["reason"] == "readiness");
    assert(again.d["status_uptime_ms"].as<uint64_t>() == receivedAt);
    assert(again.d["uptime_ms"].as<uint64_t>() == nativeNow);

    // A slow configured poll widens the bound to three polls.
    ble._statusPollMs = 60000;
    poll(ble, paused);
    nativeNow += 170000;
    assert(publish(ble).ready());
    nativeNow += 10001;
    assert(publish(ble).blocked("status_stale"));

    // A new MQTT session starts unknown and needs a new sample.
    ble._statusPollMs = 10000;
    poll(ble, paused);
    obs::Snapshot s;
    assert(ble.invalidateSessionObservation(s));
    assert(s.reason == obs::Reason::MqttConnected && !s.hasStatus && !s.startReady);
    Seen seen = publish(ble);
    assert(seen.blocked("status_unknown") && seen.d["configured_current_a"].isNull());
    assert(seen.sequence() == s.sequence);
    poll(ble, paused);
    assert(publish(ble).ready());
}

void reconnectNeedsFreshSamples() {
    WallboxBLE ble;
    assert(publish(ble).blocked("status_unknown") || publish(ble).blocked("ble_disconnected"));
    linkUp(ble);
    assert(publish(ble).blocked("status_unknown"));
    poll(ble, paused);
    Seen seen = publish(ble);
    assert(seen.ready() && seen.d["start_blocked_reason"].isNull());
    assert(!admissionBlocksStart(ble));
    const uint32_t epoch = seen.d["link_epoch"].as<uint32_t>();

    // Transport state is honoured even before the BLE task records the loss.
    ble.connected = false;
    assert(publish(ble).blocked("ble_disconnected"));
    disconnect(ble);
    seen = publish(ble);
    assert(seen.blocked("ble_disconnected"));
    for (const char* key : {"status", "status_uptime_ms", "power_kw", "configured_current_a",
                            "charger_l1_a", "lock_status", "power_boost_limit_a"})
        assert(seen.d[key].isNull());
    poll(ble, paused);  // nothing is accepted while down
    assert(publish(ble).d["status"].isNull());

    reconnect(ble);
    seen = publish(ble);
    assert(seen.d["link_epoch"].as<uint32_t>() == epoch + 1);
    assert(seen.blocked("status_unknown") && seen.d["charger_l1_a"].isNull());
    ble._observeSessionLock("{\"r\":{\"lock_status\":1}}");
    assert(publish(ble).blocked("status_unknown"));  // lock alone is not enough
    poll(ble, paused);
    assert(publish(ble).ready());
}

void sessionStates() {
    WallboxBLE ble;
    linkUp(ble);
    for (const char* started : {charging, waiting, "{\"r\":{\"st\":4,\"cp\":0.5}}"}) {
        poll(ble, started);
        assert(publish(ble).blocked("session_started"));
    }
    poll(ble, paused);
    assert(publish(ble).ready());
    // Original (Zentri) Pulsar: its st 2 is idle; actual charging still blocks.
    ble._isZentri = true;
    ble._chgProject = "";
    poll(ble, waiting);
    assert(publish(ble).ready());
    poll(ble, charging);
    assert(publish(ble).blocked("session_started"));
}

// M3-F10: the physical STOP is observable before a new START is admissible.
void stopVisibleBeforeReady() {
    WallboxBLE ble;
    linkUp(ble);
    poll(ble, paused);
    assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
    ble.expect("r_dat", "null", paused);
    ble.expect("s_cmode", "{\"mode\":0}", ack);
    ble.drain();
    assert(publish(ble).blocked("interlock"));
    ble._observeResumePolicy(automatic);
    ble._observeResumePolicy(automatic);
    poll(ble, charging);
    Seen seen = publish(ble);
    assert(seen.blocked("interlock") && seen.d["resume_state"] == "charging");
    assert(admissionBlocksStart(ble));

    // Stopped from the Wallbox app: power is visibly zero, START not yet ready.
    nativeNow += 10000;
    poll(ble, paused);
    seen = publish(ble);
    assert(seen.d["power_kw"] == 0 && seen.d["charger_l1_a"] == 0.0);
    assert(seen.blocked("interlock") && seen.d["resume_state"] == "charging");
    assert(admissionBlocksStart(ble));
    nativeNow += 10000;
    poll(ble, paused);
    seen = publish(ble);
    assert(seen.blocked("interlock") && seen.d["resume_state"] == "policy-waiting");

    // The override reading arrives on its own poll; the envelope announces the
    // change while the status sample keeps its age.
    const uint64_t statusAt = seen.d["status_uptime_ms"].as<uint64_t>();
    const uint64_t before = seen.sequence();
    nativeNow += 4000;
    ble._observeResumePolicy(overridden);
    seen = publish(ble);
    assert(seen.ready() && seen.d["resume_state"] == "idle");
    assert(seen.sequence() > before && seen.d["reason"] == "readiness");
    assert(seen.d["status_uptime_ms"].as<uint64_t>() == statusAt);
    assert(!admissionBlocksStart(ble));
}

// The published view of a failed poll between settled readings and the
// override reading, through the production status read.
void failedPollReadiness() {
    WallboxBLE ble;
    linkUp(ble);
    poll(ble, paused);
    assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
    ble.expect("r_dat", "null", paused);
    ble.expect("s_cmode", "{\"mode\":0}", ack);
    ble.drain();
    ble._observeResumePolicy(automatic);
    ble._observeResumePolicy(automatic);
    poll(ble, charging);
    poll(ble, paused);
    poll(ble, paused);
    ble.expect("r_dat", "null", "");
    ble.expect("r_dat", "null", "");
    const auto failed = ble._readPolledStatus();
    assert(failed.status.isEmpty() && ble.expected.empty());
    ble._observeSessionStatus(failed.observation, failed.observedAt);
    ble._observeResumePolicy(overridden);
    Seen seen = publish(ble);
    assert(seen.blocked("interlock") && seen.d["resume_state"] == "policy-waiting");
    assert(admissionBlocksStart(ble));
    poll(ble, paused);
    assert(publish(ble).blocked("interlock"));
    poll(ble, paused);
    assert(publish(ble).ready() && !admissionBlocksStart(ble));
}

// The plain w_cha path also keeps its recent-start window.
void recentStartWindow() {
    WallboxBLE ble;
    linkUp(ble);
    poll(ble, paused);
    assert(ble.enqueueRequest("w_cha", "1"));
    ble.expect("r_dat", "null", paused);
    ble.expect("w_cha", "1", ack);
    ble.drain();
    nativeNow += 1000;
    poll(ble, charging);
    poll(ble, paused);
    assert(publish(ble).blocked("interlock"));
    poll(ble, paused);
    Seen seen = publish(ble);
    assert(seen.d["resume_state"] == "idle" && seen.blocked("recent_start"));
    assert(!admissionBlocksStart(ble));  // admitted, but the write would be skipped
    nativeNow += wb_stop_guard::kRecentStartMs;
    poll(ble, paused);
    assert(publish(ble).ready());
}

void unresolvedAndRecovery() {
    WallboxBLE ble;
    linkUp(ble);
    poll(ble, paused);
    assert(ble.enqueueRequest("s_cmode", "{\"mode\":0}"));
    ble.expect("r_dat", "null", paused);
    ble.expect("s_cmode", "{\"mode\":0}", ack);
    ble.drain();
    nativeNow += wb_resume_guard::Guard::kUnresolvedMs;
    ble._resumeGuard.tick(nativeNow);
    poll(ble, paused);
    Seen seen = publish(ble);
    assert(seen.blocked("interlock") && seen.d["resume_state"] == "unresolved");
    assert(seen.d["recovery_required"] == false && admissionBlocksStart(ble));

    // STOP races a committed START: recovery stays latched after settling.
    WallboxBLE raced;
    linkUp(raced);
    poll(raced, paused);
    assert(raced.enqueueRequest("w_cha", "1"));
    raced.expect("r_dat", "null", paused);
    raced.expect("w_cha", "1", ack, [&] { assert(raced.enqueueRequest("w_cha", "2")); });
    raced.expect("r_dat", "null", charging);
    raced.expect("w_cha", "2", ack);
    raced.drain();
    seen = publish(raced);
    assert(seen.blocked("recovery_required") && seen.d["recovery_required"] == true);
    raced.drain();
    for (int i = 0; i < 3; ++i) {
        nativeNow += 20000;
        poll(raced, paused);
    }
    seen = publish(raced);
    assert(seen.blocked("recovery_required") && seen.d["resume_state"] == "recovery-required");
    assert(admissionBlocksStart(raced));
}

void pendingStopIsAuthoritative() {
    WallboxBLE ble;
    linkUp(ble);
    poll(ble, paused);
    assert(publish(ble).ready());
    // Admission alone flips readiness, before the BLE task runs the STOP.
    assert(ble.enqueueRequest("w_cha", "2"));
    Seen seen = publish(ble);
    assert(seen.blocked("stop_pending") && seen.d["reason"] == "readiness");
    assert(admissionBlocksStart(ble));

    // Retained across a link loss, and still blocking on fresh samples.
    WallboxBLE offline;
    linkUp(offline);
    disconnect(offline);
    assert(offline.enqueueRequest("w_cha", "2"));
    assert(publish(offline).blocked("ble_disconnected"));
    reconnect(offline);
    poll(offline, paused);
    assert(publish(offline).blocked("stop_pending"));
    assert(admissionBlocksStart(offline));
}

void powerBoostStates() {
    WallboxBLE ble;
    linkUp(ble);
    Seen seen = publish(ble);
    assert(seen.d["power_boost_state"] == "unknown");
    assert(seen.d["power_boost_limit_a"].isNull() && seen.d["power_boost_uptime_ms"].isNull());

    ble.expect("r_hsh", "null", "{\"r\":16}");
    const uint64_t readAt = nativeNow;
    ble._readPowerBoost();
    seen = publish(ble);
    assert(seen.d["power_boost_state"] == "enabled" && seen.d["power_boost_limit_a"] == 16);
    assert(seen.d["power_boost_uptime_ms"].as<uint64_t>() == readAt);
    assert(seen.d["reason"] == "power_boost");

    // No polling: later samples and MQTT sessions keep the original read time.
    nativeNow += 3600000;
    poll(ble, paused);
    seen = publish(ble);
    assert(seen.d["power_boost_uptime_ms"].as<uint64_t>() == readAt);
    assert(seen.d["status_uptime_ms"].as<uint64_t>() == nativeNow);
    obs::Snapshot s;
    assert(ble.invalidateSessionObservation(s));
    assert(s.powerBoost.known() && s.powerBoost.uptimeMs == readAt);

    ble.expect("r_hsh", "null", "{\"r\":-16}");
    ble._readPowerBoost();
    seen = publish(ble);
    assert(seen.d["power_boost_state"] == "disabled" && seen.d["power_boost_limit_a"] == 16);

    ble.expect("r_hsh", "null", "");
    ble._readPowerBoost();
    seen = publish(ble);
    assert(seen.d["power_boost_state"] == "unknown" && seen.d["power_boost_limit_a"].isNull());

    ble.expect("r_hsh", "null", "{\"r\":16}");
    ble._readPowerBoost();
    disconnect(ble);
    assert(publish(ble).d["power_boost_state"] == "unknown");
    reconnect(ble);  // the previous link's read is not evidence
    assert(publish(ble).d["power_boost_state"] == "unknown");
}

void existingFieldsKept() {
    WallboxBLE ble;
    linkUp(ble);
    poll(ble, paused);
    const Seen seen = publish(ble);
    for (const char* key : {"version", "boot_id", "sequence", "uptime_ms", "link_epoch",
                            "ble_connected", "plug_state", "continuity", "reason", "status",
                            "status_uptime_ms", "power_kw", "usid", "s", "lock_status",
                            "lock_uptime_ms", "charger_status", "charger_status_uptime_ms",
                            "protocol"})
        assert(!seen.d[key].isUnbound());
    assert(seen.d["version"] == 1 && seen.d["continuity"] == "unproven");
}

JsonDocument lastResult(const WallboxBLE& ble, const char* id) {
    assert(!ble.publications.empty());
    JsonDocument d;
    assert(deserializeJson(d, ble.publications.back()) == DeserializationError::Ok);
    assert(d["command_id"] == id);
    return d;
}

void expectResult(WallboxBLE& ble, const char* id, const char* result, const char* reason) {
    const JsonDocument d = lastResult(ble, id);
    if (d["result"] != result || (reason ? d["reason"] != reason : !d["reason"].isNull())) {
        std::fprintf(stderr, "unexpected result: %s\n", ble.publications.back().c_str());
        assert(false);
    }
    // A command result never carries a physical outcome.
    assert(d["charging"].isUnbound() && d["verified"].isUnbound() && d["power_kw"].isUnbound());
    assert(d["result"] != "verified");
}

void commandPayloads() {
    wb_command_result::Request r;
    for (const char* plain : {"start", "stop", "1", "2", "pause", "", "[1]"})
        assert(!wb_command_result::parseCharging(plain, r) && !r.id[0] && !r.error);
    assert(wb_command_result::parseCharging(" {\"action\":\"start\",\"id\":\"ha-1_a.b\"}", r));
    assert(!r.error && std::strcmp(r.action, "start") == 0 && std::strcmp(r.id, "ha-1_a.b") == 0);
    assert(wb_command_result::parseCharging("{\"action\":\"resume\"}", r) && !r.error && !r.id[0]);
    assert(wb_command_result::parseCharging("{", r) && std::strcmp(r.error, "invalid_payload") == 0);
    assert(wb_command_result::parseCharging("{\"action\":\"go\",\"id\":\"x\"}", r));
    assert(std::strcmp(r.error, "unknown_action") == 0 && std::strcmp(r.id, "x") == 0);
    const std::string longest(wb_command_result::kMaxIdLength, 'a');
    for (const std::string& id : {std::string("\"\""), std::string("\"a b\""), std::string("7"),
                                  "\"" + longest + "a\""}) {
        const std::string start = "{\"action\":\"start\",\"id\":" + id + "}";
        assert(wb_command_result::parseCharging(start.c_str(), r));
        assert(r.error && std::strcmp(r.error, "invalid_id") == 0 && !r.id[0]);
        // A STOP always runs, even when its id cannot be echoed.
        const std::string stop = "{\"action\":\"stop\",\"id\":" + id + "}";
        assert(wb_command_result::parseCharging(stop.c_str(), r));
        assert(!r.error && std::strcmp(r.action, "stop") == 0 && !r.id[0]);
    }
    const std::string ok = "{\"action\":\"start\",\"id\":\"" + longest + "\"}";
    assert(wb_command_result::parseCharging(ok.c_str(), r) && !r.error && longest == r.id);
}

uint32_t send(WallboxBLE& ble, const char* met, const char* par, const char* id) {
    return ble.enqueueRequest(met, par, WallboxBLE::ReplyMode::MQTT_PUBLISH, nullptr, 0, id);
}

void commandResults() {
    WallboxBLE ble;
    ble._mqttPubEnabled = true;
    ble.setSessionBootId("0123456789abcdef0123456789abcdef");
    linkUp(ble);
    poll(ble, paused);
    JsonDocument d;
    assert(deserializeJson(d, ble.commandResultJson("c0", "accepted", nullptr)) ==
           DeserializationError::Ok);
    assert(d["result"] == "accepted" && d["reason"].isNull() && d["link_epoch"] == 1);
    assert(d["boot_id"] == "0123456789abcdef0123456789abcdef");

    // Dispatched and acknowledged is still not charging.
    assert(send(ble, "w_cha", "1", "c1"));
    ble.expect("r_dat", "null", paused);
    ble.expect("w_cha", "1", ack, [] { nativeNow += 500; });
    ble.drain();
    expectResult(ble, "c1", "dispatched", nullptr);
    const uint64_t dispatchedAt = lastResult(ble, "c1")["uptime_ms"].as<uint64_t>();
    Seen seen = publish(ble);
    assert(seen.d["power_kw"] == 0 && seen.d["resume_state"] == "pending");
    assert(seen.d["status_uptime_ms"].as<uint64_t>() < dispatchedAt);

    // Blocked at admission, and blocked by the guard at execution.
    assert(send(ble, "w_cha", "1", "c2"));
    ble.drain();
    expectResult(ble, "c2", "not_dispatched", "interlocked-at-admission");

    WallboxBLE lost;
    lost._mqttPubEnabled = true;
    assert(send(lost, "w_cha", "1", "c3"));
    lost.expect("r_dat", "null", paused);
    lost.expect("w_cha", "1", "");
    lost.drain();
    expectResult(lost, "c3", "failed", "unacknowledged");

    WallboxBLE started;
    started._mqttPubEnabled = true;
    assert(send(started, "w_cha", "1", "c4"));
    started.expect("r_dat", "null", charging);
    started.drain();
    expectResult(started, "c4", "not_dispatched", "already-started");

    WallboxBLE unreadable;
    unreadable._mqttPubEnabled = true;
    assert(send(unreadable, "w_cha", "1", "c5"));
    unreadable.expect("r_dat", "null", "");
    unreadable.drain();
    expectResult(unreadable, "c5", "not_dispatched", "not_sent");

    WallboxBLE superseded;
    superseded._mqttPubEnabled = true;
    assert(send(superseded, "w_cha", "1", "c6"));
    assert(send(superseded, "w_cha", "2", "c7"));
    superseded.expect("r_dat", "null", paused);
    superseded.drain();  // STOP first: nothing to stop
    expectResult(superseded, "c7", "not_dispatched", "not-charging");
    superseded.drain();
    expectResult(superseded, "c6", "not_dispatched", "cancelled-by-stop-or-reconciliation");

    WallboxBLE resume;
    resume._mqttPubEnabled = true;
    assert(send(resume, "s_cmode", "{\"mode\":0}", "c8"));
    resume.expect("r_dat", "null", paused);
    resume.expect("s_cmode", "{\"mode\":0}", ack);
    resume.drain();
    expectResult(resume, "c8", "dispatched", nullptr);
    assert(send(resume, "w_cha", "2", "c9"));
    resume.expect("r_dat", "null", charging);
    resume.expect("w_cha", "2", ack);
    resume.drain();
    expectResult(resume, "c9", "dispatched", nullptr);
    assert(lastResult(resume, "c9")["resume_state"] != "idle");

    // Without an id nothing new is published.
    WallboxBLE plain;
    plain._mqttPubEnabled = true;
    assert(plain.enqueueRequest("w_cha", "1"));
    plain.expect("r_dat", "null", paused);
    plain.expect("w_cha", "1", ack);
    plain.drain();
    for (const String& body : plain.publications)
        assert(body.find("command_id") == String::npos);
}

// Commitment precedes the NimBLE write, so a committed attempt without an
// accepting reply is "failed" whether or not any byte reached the charger.
void dispatchCommitment() {
    struct Command { const char* met; const char* par; const char* preflight; };
    const Command commands[] = {
        {"w_cha", "1", paused},
        {"w_cha", "2", charging},
        {"s_cmode", "{\"mode\":0}", paused},
    };
    for (const Command& c : commands) {
        // The write fails and drops the link, as _sendCommandDirect does.
        WallboxBLE writeFailed;
        writeFailed._mqttPubEnabled = true;
        assert(send(writeFailed, c.met, c.par, "w1"));
        writeFailed.expect("r_dat", "null", c.preflight);
        writeFailed.expect(c.met, c.par, "", [&] { writeFailed.connected = false; });
        writeFailed.drain();
        expectResult(writeFailed, "w1", "failed", "unacknowledged");

        WallboxBLE refused;
        refused._mqttPubEnabled = true;
        assert(send(refused, c.met, c.par, "w2"));
        refused.expect("r_dat", "null", c.preflight);
        refused.expect(c.met, c.par, "{\"error\":{\"code\":6}}");
        refused.drain();
        expectResult(refused, "w2", "failed", "unacknowledged");

        // The link drops after the preflight but before commitment.
        WallboxBLE uncommitted;
        uncommitted._mqttPubEnabled = true;
        assert(send(uncommitted, c.met, c.par, "w3"));
        uncommitted.expect("r_dat", "null", c.preflight);
        uncommitted.beforeCommit = [&] { uncommitted.connected = false; };
        uncommitted.drain();
        const bool stop = std::strcmp(c.par, "2") == 0;
        expectResult(uncommitted, "w3", "not_dispatched", stop ? "interlock" : "not_sent");
        assert(uncommitted.wire.size() == 1);  // The preflight only.

        WallboxBLE accepted;
        accepted._mqttPubEnabled = true;
        assert(send(accepted, c.met, c.par, "w4"));
        accepted.expect("r_dat", "null", c.preflight);
        accepted.expect(c.met, c.par, ack);
        accepted.drain();
        expectResult(accepted, "w4", "dispatched", nullptr);
    }
    // An unreadable resume preflight writes nothing but latches the guard.
    WallboxBLE unreadable;
    unreadable._mqttPubEnabled = true;
    assert(send(unreadable, "s_cmode", "{\"mode\":0}", "w5"));
    unreadable.expect("r_dat", "null", "");
    unreadable.drain();
    expectResult(unreadable, "w5", "not_dispatched", "interlock");
    assert(lastResult(unreadable, "w5")["resume_state"] == "failed");
    assert(unreadable.wire.size() == 1);
}

// Published bodies on response/charging, in the order the handler produced them.
std::vector<String> handled;
bool route(const char* sub, const char* payload) {
    return wb_charging_command::handle(sub, payload,
        [](const String& body) { handled.push_back(body); });
}

JsonDocument parsed(const String& body) {
    JsonDocument d;
    assert(deserializeJson(d, body) == DeserializationError::Ok);
    return d;
}

// The BLE task's drain: execute, then report any guard transition.
void execute(WallboxBLE& ble) {
    ble.drain();
    ble._reportResumeState();
    assert(ble.expected.empty());
}

// The execution result for an id; guard messages may follow it on the topic.
void expectResultAnywhere(const WallboxBLE& ble, const char* id, const char* result) {
    for (auto it = ble.publications.rbegin(); it != ble.publications.rend(); ++it) {
        const JsonDocument d = parsed(*it);
        if (d["command_id"] == id) {
            assert(d["result"] == result);
            return;
        }
    }
    assert(false);
}

// The locked and paused override paths: where readiness is published, the
// production planner's s_cmode START is admitted and written.
void resumeReadiness() {
    WallboxBLE& ble = wallboxBLE;
    ble._mqttPubEnabled = true;
    ble.paused = true;  // Manual override: control_mode=1.
    linkUp(ble);
    const char* locked = "{\"r\":{\"st\":6,\"cp\":0}}";
    for (const char* status : {locked, paused}) {
        poll(ble, status);
        assert(publish(ble).ready());
        assert(route("charging", "{\"action\":\"start\",\"id\":\"r1\"}"));
        assert(ble.queue.back().blockedPositive == false);
        assert(std::strcmp(ble.queue.back().met, "s_cmode") == 0);
        ble.expect("r_dat", "null", status);
        ble.expect("s_cmode", "{\"mode\":0}", ack);
        execute(ble);
        expectResultAnywhere(ble, "r1", "dispatched");
        // Externally stopped again after verified charging.
        ble._observeResumePolicy(automatic);
        ble._observeResumePolicy(automatic);
        poll(ble, charging);
        poll(ble, paused);
        poll(ble, paused);
        ble._observeResumePolicy(overridden);
        assert(publish(ble).ready());
        nativeNow += 30000;
    }

    // Difference 1: recent_start. The window applies to w_cha only, so a resume
    // would be written; readiness returns when the 20 s window ends.
    ble.paused = false;
    poll(ble, paused);
    assert(route("charging", "start"));
    ble.expect("r_dat", "null", paused);
    ble.expect("w_cha", "1", ack);
    execute(ble);
    poll(ble, charging);
    poll(ble, paused);
    poll(ble, paused);
    ble.paused = true;
    assert(publish(ble).blocked("recent_start"));
    assert(route("charging", "start"));
    ble.expect("r_dat", "null", paused);
    ble.expect("s_cmode", "{\"mode\":0}", ack);
    execute(ble);

    // Difference 2: st 2 under an override. Readiness stays false for as long
    // as st 2 lasts, although a START would be routed to s_cmode and written.
    WallboxBLE waitingCar;
    waitingCar._mqttPubEnabled = true;
    linkUp(waitingCar);
    for (int i = 0; i < 30; ++i) {
        nativeNow += 10000;
        poll(waitingCar, waiting);
        assert(publish(waitingCar).blocked("session_started"));
    }
    // If the charger rejects it (measured for st 2), the guard latches.
    assert(send(waitingCar, "s_cmode", "{\"mode\":0}", "r2"));
    waitingCar.expect("r_dat", "null", waiting);
    waitingCar.expect("s_cmode", "{\"mode\":0}", "{\"error\":{\"code\":6}}");
    execute(waitingCar);
    expectResultAnywhere(waitingCar, "r2", "failed");
    assert(publish(waitingCar).d["resume_state"] == "failed");

    // Not a readiness/execution difference: only st 4 or 0 settles a verified
    // session, so st 6 keeps both readiness and execution blocked.
    WallboxBLE lockedAfter;
    linkUp(lockedAfter);
    poll(lockedAfter, paused);
    assert(lockedAfter.enqueueRequest("s_cmode", "{\"mode\":0}"));
    lockedAfter.expect("r_dat", "null", paused);
    lockedAfter.expect("s_cmode", "{\"mode\":0}", ack);
    lockedAfter.drain();
    poll(lockedAfter, charging);
    for (int i = 0; i < 5; ++i) poll(lockedAfter, locked);
    assert(publish(lockedAfter).blocked("interlock"));
    assert(publish(lockedAfter).d["resume_state"] == "charging");

    // STOP is the ordinary way out of st 2 and leads back to readiness.
    WallboxBLE stopped;
    linkUp(stopped);
    poll(stopped, waiting);
    assert(stopped.enqueueRequest("w_cha", "2"));
    stopped.expect("r_dat", "null", waiting);
    stopped.expect("w_cha", "2", ack);
    stopped.drain();
    poll(stopped, paused);
    poll(stopped, paused);
    assert(publish(stopped).ready());
}

// The production MQTT routing of the charging topics.
void mqttRouting() {
    WallboxBLE& ble = wallboxBLE;
    ble._mqttPubEnabled = true;
    ble.setSessionBootId("0123456789abcdef0123456789abcdef");
    linkUp(ble);
    poll(ble, paused);

    // Plain START: queued, nothing published at admission.
    assert(route("charging", "start") && handled.empty());
    ble.expect("r_dat", "null", paused);
    ble.expect("w_cha", "1", ack);
    execute(ble);
    poll(ble, charging);
    ble.publications.clear();

    // Correlated STOP and a plain duplicate share the topic.
    assert(route("charging", "{\"action\":\"stop\",\"id\":\"m1\"}"));
    assert(handled.size() == 1);
    JsonDocument d = parsed(handled[0]);
    assert(d["command_id"] == "m1" && d["result"] == "accepted" && d["reason"].isNull());
    assert(!route("charging", "stop"));  // The slot is occupied.
    d = parsed(handled.back());
    assert(d["error"] == "busy" && d["command_id"].isUnbound() && d["result"].isUnbound());
    ble.expect("r_dat", "null", charging);
    ble.expect("w_cha", "2", ack);
    execute(ble);

    // Accepted comes from admission only; execution reports another result.
    int results = 0, legacy = 0;
    for (const String& body : ble.publications) {
        d = parsed(body);
        if (d["command_id"].isUnbound()) {
            assert(d["result"].isUnbound());
            ++legacy;
        } else {
            assert(d["command_id"] == "m1" && d["result"] == "dispatched");
            ++results;
        }
    }
    // The guard transition follows the result, so "latest" is not the result.
    assert(results == 1 && legacy > 0);
    assert(parsed(ble.publications.back())["command_id"].isUnbound());

    // Plain STOP keeps its pending reply.
    poll(ble, paused);
    poll(ble, paused);
    handled.clear();
    assert(route("charging", "STOP") && handled.size() == 1);
    assert(handled[0] == "{\"status\":\"pending\",\"stop\":\"unconfirmed\"}");
    ble.expect("r_dat", "null", paused);
    execute(ble);

    // Rejections and planner skips: one result, no "accepted", nothing queued.
    struct Case { const char* sub; const char* payload; const char* result; const char* reason; };
    const Case cases[] = {
        {"charging", "{\"action\":\"go\",\"id\":\"m2\"}", "rejected", "unknown_action"},
        {"charging", "{\"action\":\"resume\",\"id\":\"m2\"}", "not_dispatched", "not-paused"},
    };
    for (const Case& c : cases) {
        handled.clear();
        assert(!route(c.sub, c.payload) && ble.queue.empty() && handled.size() == 1);
        d = parsed(handled[0]);
        assert(d["command_id"] == "m2" && d["result"] == c.result && d["reason"] == c.reason);
    }
    handled.clear();
    ble.charging = true;
    assert(!route("charging", "{\"action\":\"start\",\"id\":\"m3\"}"));
    assert(parsed(handled.back())["reason"] == "already-in-target-state");
    assert(!route("charging", "start"));
    assert(handled.back() == "{\"status\":\"ok\",\"skipped\":\"already-in-target-state\"}");
    ble.charging = false;
    assert(!route("resume_schedule", ""));
    assert(handled.back() == "{\"status\":\"ok\",\"skipped\":\"not-paused\"}");
    // Only cmd/charging takes the JSON form.
    ble.paused = false;
    assert(!route("resume_schedule", "{\"action\":\"start\",\"id\":\"m4\"}"));
    assert(handled.back().find("command_id") == String::npos);
    handled.clear();
    assert(!route("charging", "dance") && handled.empty() && ble.queue.empty());

    // A full queue.
    ble.queueFull = true;
    assert(!route("charging", "start"));
    assert(handled.back() == "{\"error\":\"busy\",\"retry\":true}");
    assert(!route("charging", "{\"action\":\"start\",\"id\":\"m5\"}"));
    assert(parsed(handled.back())["reason"] == "busy");
    ble.queueFull = false;

    // BLE down: START is refused; STOP is still queued.
    ble.connected = false;
    for (const char* sub : {"charging", "resume_schedule", "recover_resume"}) {
        assert(!route(sub, "start"));
        assert(handled.back() == "{\"error\":\"ble_disconnected\",\"retry\":true}");
    }
    assert(!route("charging", "{\"action\":\"start\",\"id\":\"m6\"}"));
    assert(parsed(handled.back())["reason"] == "ble_disconnected" && ble.queue.empty());
    assert(route("charging", "{\"action\":\"stop\",\"id\":\"m7\"}"));
    assert(parsed(handled.back())["result"] == "accepted");

    assert(wb_charging_command::handles("charging"));
    assert(wb_charging_command::handles("resume_schedule"));
    assert(wb_charging_command::handles("recover_resume"));
    assert(!wb_charging_command::handles("current") && !wb_charging_command::handles("lock"));
}

// Largest serialization of every field at once (not a reachable state).
void sizes() {
    obs::Snapshot s;
    s.sequence = s.uptimeMs = s.statusUptimeMs = s.lockUptimeMs = s.chargerStatusUptimeMs =
        s.sessionMarker = UINT64_MAX;
    s.linkEpoch = s.usid = UINT32_MAX;
    s.bleConnected = false;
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
    s.startReady = false;
    s.startBlock = "recovery_required";
    s.resumeState = "recovery-required";
    s.recoveryRequired = false;
    const size_t observation =
        obs::serialize(s, "0123456789abcdef0123456789abcdef").size();
    const std::string id(wb_command_result::kMaxIdLength, 'a');
    const size_t result = wb_command_result::json(id.c_str(), "not_dispatched",
        "cancelled-by-stop-or-reconciliation",
        {"0123456789abcdef0123456789abcdef", UINT32_MAX, UINT64_MAX,
         "recovery-required"}).size();
    std::printf("observation_max_bytes=%zu result_max_bytes=%zu\n", observation, result);
    // PubSubClient::publish needs header (5) + topic length (2) + topic +
    // payload within the 1024-byte buffer. Leave room for a 64-char device id.
    const size_t topic = std::strlen("wallbox//session_observation") + 64;
    assert(5 + 2 + topic + observation <= 1024);
    assert(result < 384);
}
}

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "";
    if (scenario == "sources") sources();
    else if (scenario == "publication") publicationDoesNotRefresh();
    else if (scenario == "reconnect") reconnectNeedsFreshSamples();
    else if (scenario == "session-states") sessionStates();
    else if (scenario == "stop-visible-before-ready") stopVisibleBeforeReady();
    else if (scenario == "recent-start") recentStartWindow();
    else if (scenario == "unresolved-and-recovery") unresolvedAndRecovery();
    else if (scenario == "pending-stop") pendingStopIsAuthoritative();
    else if (scenario == "power-boost") powerBoostStates();
    else if (scenario == "existing-fields") existingFieldsKept();
    else if (scenario == "command-payloads") commandPayloads();
    else if (scenario == "command-results") commandResults();
    else if (scenario == "dispatch-commitment") dispatchCommitment();
    else if (scenario == "resume-readiness") resumeReadiness();
    else if (scenario == "mqtt-routing") mqttRouting();
    else if (scenario == "failed-poll-readiness") failedPollReadiness();
    else if (scenario == "sizes") sizes();
    else return 2;
    return 0;
}
