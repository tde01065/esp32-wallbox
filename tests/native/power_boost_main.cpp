// Offline tests of typed Power Boost control. The charger is SIMULATED: the
// r_hsh/w_hsh replies below model the behaviour physically verified on one
// Pulsar MAX Pro (firmware 6.14.7, docs/CHARGER_QUIRKS.md §7) plus failure
// cases that were NOT observed on hardware. Passing these tests does not prove
// charger behaviour.
#include "wb_ble.h"
#include "wb_log.h"
#include "wb_power_boost.h"

#include <cassert>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>

WallboxBLE wallboxBLE;
NativeLog Log;
uint64_t nativeNow = 1000;

namespace {
using namespace wb_power_boost;

const char* ack = "{\"r\":0}";
const char* enabled16 = "{\"r\":16}";
const char* disabled16 = "{\"r\":-16}";

bool has(const String& text, const char* part) { return text.find(part) != String::npos; }

void expectUnknown(const char* reply) {
    const Sample s = parseRead(reply, 5, 1);
    if (s.known() || s.activation != Activation::Unknown || !s.error) {
        std::fprintf(stderr, "reply treated as known: %s\n", reply);
        assert(false);
    }
}

String run(WallboxBLE& ble, const char* par) {
    assert(ble.enqueueRequest(kQueueMethod, par, WallboxBLE::ReplyMode::MQTT_PUBLISH) != 0);
    WallboxBLE::BleReq req;
    assert(ble._takeNextRequest(req));
    const String result = ble._executePowerBoostRequest(req);
    assert(ble.expected.empty());
    return result;
}

void readsAndMalformed() {
    Sample s = parseRead(enabled16, 7, 3);
    assert(s.activation == Activation::Enabled && s.limitA == 16 && s.uptimeMs == 7 &&
           s.link == 3 && !s.error);
    s = parseRead(disabled16, 7, 3);
    assert(s.activation == Activation::Disabled && s.limitA == 16);
    s = parseRead("{\"id\":9,\"error\":null,\"r\":-63}", 7, 3);
    assert(s.activation == Activation::Disabled && s.limitA == 63);
    for (const char* reply : {"", " ", "not JSON", "{", "null", "[]", "16", "{}",
                              "{\"r\":null}", "{\"r\":\"16\"}", "{\"r\":16.5}",
                              "{\"r\":true}", "{\"r\":[16]}", "{\"r\":0}", "{\"r\":5}",
                              "{\"r\":-5}", "{\"r\":101}", "{\"r\":-101}",
                              "{\"error\":{\"code\":1},\"r\":16}",
                              "{\"error\":{\"code\":1,\"message\":\"No dispatch method found\"}}",
                              "{\"error\":\"x\",\"r\":-16}", "{\"error\":0,\"r\":16}"})
        expectUnknown(reply);
    // Signed range boundaries: checked before any negation (INT_MIN is UB).
    char reply[48];
    for (const long long value : {(long long)INT_MIN, (long long)INT_MIN + 1, -101LL, -5LL,
                                  0LL, 5LL, 101LL, (long long)INT_MAX - 1, (long long)INT_MAX,
                                  (long long)INT_MAX + 1, (long long)INT_MIN - 1}) {
        std::snprintf(reply, sizeof(reply), "{\"r\":%lld}", value);
        expectUnknown(reply);
    }
    for (const int value : {6, 100, -6, -100, 63, -63}) {
        std::snprintf(reply, sizeof(reply), "{\"r\":%d}", value);
        s = parseRead(reply, 1, 1);
        assert(s.known() && s.limitA == (value > 0 ? value : -value));   // exact, unclamped
        assert((s.activation == Activation::Enabled) == (value > 0));
    }
    assert(std::strcmp(parseRead("{\"r\":-2147483648}", 1, 1).error, "out_of_range") == 0);
    assert(std::strcmp(parseRead("", 1, 1).error, "no_response") == 0);
    assert(std::strcmp(parseRead("{\"r\":0}", 1, 1).error, "out_of_range") == 0);
    assert(std::strcmp(parseRead("{\"error\":{},\"r\":16}", 1, 1).error, "error_response") == 0);
}

void requestsAndAcks() {
    Request r;
    assert(parseRequest("read", r) && r == Request::Read);
    assert(parseRequest("enable", r) && r == Request::Enable);
    assert(parseRequest("DISABLE", r) && r == Request::Disable);
    for (const char* bad : {"", "16", "-16", "0", "1", "on", "off", "true", "enable ",
                            " disable", "\"enable\"", "{\"enable\":1}", "enabled", "toggle"})
        assert(!parseRequest(bad, r));
    assert(!parseRequest(nullptr, r));
    const String rejected = rejectionJson(nullptr, "invalid_payload");
    assert(rejected == "{\"request\":null,\"result\":\"rejected\",\"reason\":\"invalid_payload\","
                       "\"written\":null,\"power_boost\":null}");

    assert(writeAcknowledged(ack));
    assert(writeAcknowledged("{\"id\":4,\"error\":null,\"r\":0}"));
    for (const char* bad : {"", "x", "{}", "{\"r\":null}", "{\"r\":1}", "{\"r\":\"0\"}",
                            "{\"r\":16}", "{\"error\":{\"code\":1},\"r\":0}", "[0]"})
        assert(!writeAcknowledged(bad));
}

void planning() {
    const Sample on = parseRead(enabled16, 10, 1);
    const Sample off = parseRead("{\"r\":-20}", 10, 1);
    const Sample unknown = parseRead("", 10, 1);
    assert(writeValue(Request::Enable, off) == 20);    // limit preserved, sign flipped
    assert(writeValue(Request::Disable, on) == -16);
    assert(writeValue(Request::Enable, on) == 0);      // already satisfied
    assert(writeValue(Request::Disable, off) == 0);
    assert(writeValue(Request::Enable, unknown) == 0); // never derived from unknown
    assert(writeValue(Request::Read, off) == 0);
}

void staleAndCurrent() {
    const Sample after = parseRead(enabled16, 100, 2);
    assert(verify(16, true, after, 100, 2).outcome == Outcome::Verified);
    Result r = verify(16, true, after, 101, 2);   // read before the write
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "stale_readback") == 0);
    r = verify(16, true, after, 100, 1);          // read on another link
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "stale_readback") == 0);
    r = verify(16, false, after, 100, 2);
    assert(r.outcome == Outcome::WriteFailed);
    r = verify(-16, true, after, 100, 2);
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "readback_mismatch") == 0);
    // Right activation, wrong limit, in both directions and both signs.
    r = verify(16, true, parseRead("{\"r\":25}", 100, 2), 100, 2);
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "limit_mismatch") == 0);
    r = verify(25, true, after, 100, 2);
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "limit_mismatch") == 0);
    r = verify(-16, true, parseRead("{\"r\":-12}", 100, 2), 100, 2);
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "limit_mismatch") == 0);
    r = verify(-12, true, parseRead("{\"r\":-16}", 100, 2), 100, 2);
    assert(r.outcome == Outcome::Unconfirmed && std::strcmp(r.reason, "limit_mismatch") == 0);
    assert(verify(-16, true, parseRead(disabled16, 100, 2), 100, 2).outcome == Outcome::Verified);
    // Out-of-range or zero written values can never verify (and never negate INT_MIN).
    for (const int written : {0, INT_MIN, INT_MAX, 101, -101})
        assert(verify(written, true, after, 100, 2).outcome == Outcome::Unconfirmed);

    assert(current(after, true, 2).known());
    assert(!current(after, false, 2).known());
    assert(std::strcmp(current(after, false, 2).error, "ble_disconnected") == 0);
    assert(!current(after, true, 3).known());
    assert(std::strcmp(current(after, true, 3).error, "stale_link") == 0);
}

void compatibilityFields() {
    assert(gatewayFields(Sample(), 50) ==
           ",\"chg_power_boost\":null,\"chg_power_boost_state\":\"unknown\","
           "\"chg_power_boost_age_ms\":null");
    assert(gatewayFields(parseRead(disabled16, 40, 1), 50) ==
           ",\"chg_power_boost\":16,\"chg_power_boost_state\":\"disabled\","
           "\"chg_power_boost_age_ms\":10");
    assert(gatewayFields(parseRead(enabled16, 40, 1), 40) ==
           ",\"chg_power_boost\":16,\"chg_power_boost_state\":\"enabled\","
           "\"chg_power_boost_age_ms\":0");
    WallboxBLE ble;
    assert(!has(ble.powerBoostStatusFields(), "-1"));
    assert(has(ble.powerBoostStatusFields(), "\"chg_power_boost_state\":\"unknown\""));
}

int scenario(const std::string& name) {
    WallboxBLE ble;
    if (name == "enable-from-disabled") {
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", ack);
        ble.expect("r_hsh", "null", enabled16);
        const String r = run(ble, "enable");
        assert(r == "{\"request\":\"enable\",\"result\":\"verified\",\"reason\":null,"
                    "\"written\":16,\"power_boost\":{\"state\":\"enabled\",\"limit_a\":16,"
                    "\"age_ms\":0}}");
        assert(ble.powerBoost().activation == Activation::Enabled);
    } else if (name == "disable-preserves-limit") {
        ble.expect("r_hsh", "null", "{\"r\":20}");
        ble.expect("w_hsh", "-20", ack);
        ble.expect("r_hsh", "null", "{\"r\":-20}");
        const String r = run(ble, "disable");
        assert(has(r, "\"result\":\"verified\"") && has(r, "\"written\":-20") &&
               has(r, "\"state\":\"disabled\",\"limit_a\":20"));
    } else if (name == "already-satisfied") {
        ble.expect("r_hsh", "null", enabled16);
        const String r = run(ble, "enable");
        assert(has(r, "\"result\":\"unchanged\"") && has(r, "\"written\":null"));
        assert(ble.wire.size() == 1);
        ble.expect("r_hsh", "null", disabled16);
        assert(has(run(ble, "disable"), "\"result\":\"unchanged\""));
    } else if (name == "read") {
        ble.expect("r_hsh", "null", disabled16);
        const String r = run(ble, "read");
        assert(has(r, "\"result\":\"observed\"") && has(r, "\"state\":\"disabled\""));
        assert(ble.wire.size() == 1);
    } else if (name == "read-failed-no-write") {
        for (const char* reply : {"", "{\"r\":0}", "{\"error\":{\"code\":1}}", "garbage"}) {
            ble.expect("r_hsh", "null", reply);
            const String r = run(ble, "enable");
            assert(has(r, "\"result\":\"read_failed\"") && has(r, "\"state\":\"unknown\""));
            assert(!ble.powerBoost().known());
        }
        for (const auto& io : ble.wire) assert(io.first == "r_hsh");
    } else if (name == "invalid-queued-payload") {
        // The raw /bapi topic serializes par as JSON, so it can never carry a
        // bare word; such a request is rejected without any BLE traffic.
        const String r = run(ble, "\"enable\"");
        assert(has(r, "\"result\":\"rejected\"") && has(r, "invalid_payload"));
        assert(ble.wire.empty());
    } else if (name == "write-failed") {
        for (const char* reply : {"", "{\"error\":{\"code\":1}}", "{\"r\":1}"}) {
            ble.expect("r_hsh", "null", disabled16);
            ble.expect("w_hsh", "16", reply);
            ble.expect("r_hsh", "null", disabled16);
            const String r = run(ble, "enable");
            assert(has(r, "\"result\":\"write_failed\"") &&
                   has(r, "write_not_acknowledged") && has(r, "\"state\":\"disabled\""));
        }
        // A write that took effect without an ACK is still not "verified".
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", "");
        ble.expect("r_hsh", "null", enabled16);
        assert(has(run(ble, "enable"), "\"result\":\"write_failed\""));
    } else if (name == "ack-wrong-readback") {
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", ack);
        ble.expect("r_hsh", "null", disabled16);
        String r = run(ble, "enable");
        assert(has(r, "\"result\":\"unconfirmed\"") && has(r, "readback_mismatch"));
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", ack);
        ble.expect("r_hsh", "null", "");
        r = run(ble, "enable");
        assert(has(r, "\"result\":\"unconfirmed\"") && has(r, "no_response") &&
               has(r, "\"state\":\"unknown\""));
        assert(!ble.powerBoost().known());   // pre-write state is not kept as evidence
    } else if (name == "limit-mismatch") {
        // Enable: -16 read, +16 written and ACKed, +25 read back.
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", ack);
        ble.expect("r_hsh", "null", "{\"r\":25}");
        String r = run(ble, "enable");
        assert(r == "{\"request\":\"enable\",\"result\":\"unconfirmed\","
                    "\"reason\":\"limit_mismatch\",\"written\":16,\"power_boost\":"
                    "{\"state\":\"enabled\",\"limit_a\":25,\"age_ms\":0}}");
        // Disable: +20 read, -20 written and ACKed, -16 read back.
        ble.expect("r_hsh", "null", "{\"r\":20}");
        ble.expect("w_hsh", "-20", ack);
        ble.expect("r_hsh", "null", disabled16);
        r = run(ble, "disable");
        assert(has(r, "\"result\":\"unconfirmed\"") && has(r, "limit_mismatch") &&
               has(r, "\"written\":-20") &&
               has(r, "\"state\":\"disabled\",\"limit_a\":16"));
        // The observed state is reported; no corrective write was attempted.
        assert(ble.wire.size() == 6 && ble.wire.back().first == "r_hsh");
        assert(ble.powerBoost().limitA == 16);
    } else if (name == "disconnect-during-write") {
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", "", [&ble] { ble.connected = false; });
        ble.expect("r_hsh", "null", "");
        const String r = run(ble, "enable");
        assert(has(r, "\"result\":\"write_failed\"") && has(r, "\"state\":\"unknown\""));
        assert(!ble.powerBoost().known());
    } else if (name == "disconnect-before-readback") {
        // The simulated reply still arrives, but the link is gone: not evidence.
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", ack, [&ble] { ble.connected = false; });
        ble.expect("r_hsh", "null", enabled16);
        const String r = run(ble, "enable");
        assert(has(r, "\"result\":\"unconfirmed\"") && has(r, "link_lost"));
        ble.connected = true;
        assert(!ble.powerBoost().known());
    } else if (name == "reconnect-fresh-state") {
        ble.expect("r_hsh", "null", enabled16);
        assert(ble._readPowerBoost().known());
        assert(ble.powerBoost().known());
        ble.connected = false;
        assert(!ble.powerBoost().known());
        ble.connected = true;
        ++ble._bleLinkSerial;               // a new authenticated connection
        assert(!ble.powerBoost().known());  // earlier link's sample is not current
        assert(has(ble.powerBoostStatusFields(), "\"chg_power_boost\":null"));
        ble.expect("r_hsh", "null", disabled16);
        ble._readPowerBoost();              // connect-time read
        assert(ble.powerBoost().activation == Activation::Disabled);
        nativeNow += 2500;
        assert(has(ble.powerBoostStatusFields(), "\"chg_power_boost_age_ms\":2500"));
    } else if (name == "stop-preempts") {
        // A STOP admitted after the request was claimed: no BLE traffic.
        ble._priorityStopPending = false;
        assert(ble.enqueueRequest(kQueueMethod, "enable") != 0);
        WallboxBLE::BleReq claimed;
        assert(ble._takeNextRequest(claimed));
        ble._priorityStopPending = true;
        assert(has(ble._executePowerBoostRequest(claimed), "stop_pending"));
        assert(ble.wire.empty());
        ble._priorityStopPending = false;
        // A STOP admitted while the initial read is in flight.
        ble.expect("r_hsh", "null", disabled16, [&ble] { ble._priorityStopPending = true; });
        String r = run(ble, "enable");
        assert(has(r, "\"result\":\"preempted\"") && has(r, "stop_pending"));
        assert(ble.wire.size() == 1);
        ble._priorityStopPending = false;
        ble.expect("r_hsh", "null", disabled16);
        ble.expect("w_hsh", "16", ack, [&ble] { ble._priorityStopPending = true; });
        r = run(ble, "enable");
        assert(has(r, "\"result\":\"unconfirmed\"") && has(r, "stop_pending"));
        assert(ble.wire.back().first == "w_hsh");   // no readback ahead of the STOP
        assert(!ble.powerBoost().known());
    } else if (name == "charge-interlocks-unaffected") {
        // A Power Boost request is not a charge command: it does not cancel or
        // advance the charge generation and is admitted like other requests.
        const uint32_t generation = ble._chargeGeneration.load();
        assert(ble.enqueueRequest(kQueueMethod, "read") != 0);
        assert(ble._chargeGeneration.load() == generation);
        assert(wb_stop_guard::kindOf(kQueueMethod, "enable") == wb_stop_guard::Kind::None);
        assert(!wb_resume_guard::isResumeCommand(kQueueMethod, "enable"));
    } else {
        return 2;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) return scenario(argv[1]);
    readsAndMalformed();
    requestsAndAcks();
    planning();
    staleAndCurrent();
    compatibilityFields();
    return 0;
}
