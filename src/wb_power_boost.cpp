#include "wb_power_boost.h"

#include <ArduinoJson.h>
#include <cstring>
#include <strings.h>

namespace wb_power_boost {

namespace {

bool replyObject(const String& reply, JsonDocument& d) {
    if (reply.isEmpty()) return false;
    if (deserializeJson(d, reply) != DeserializationError::Ok) return false;
    return d.is<JsonObject>() && d["error"].isNull();
}

const char* outcomeName(Outcome outcome) {
    switch (outcome) {
    case Outcome::Observed: return "observed";
    case Outcome::Unchanged: return "unchanged";
    case Outcome::Verified: return "verified";
    case Outcome::ReadFailed: return "read_failed";
    case Outcome::Preempted: return "preempted";
    case Outcome::WriteFailed: return "write_failed";
    case Outcome::Unconfirmed: return "unconfirmed";
    }
    return "unconfirmed";
}

void putState(JsonObject o, const Sample& s, uint64_t now) {
    if (!s.known()) {
        o["state"] = "unknown";
        o["limit_a"] = nullptr;
        o["age_ms"] = nullptr;
        return;
    }
    o["state"] = s.activation == Activation::Enabled ? "enabled" : "disabled";
    o["limit_a"] = s.limitA;
    o["age_ms"] = now >= s.uptimeMs ? now - s.uptimeMs : 0;
}

}  // namespace

Sample parseRead(const String& reply, uint64_t now, uint32_t link) {
    Sample s;
    s.uptimeMs = now;
    s.link = link;
    if (reply.isEmpty()) {
        s.error = "no_response";
        return s;
    }
    JsonDocument d;
    if (deserializeJson(d, reply) != DeserializationError::Ok || !d.is<JsonObject>()) {
        s.error = "malformed";
        return s;
    }
    if (!d["error"].isNull()) {
        s.error = "error_response";
        return s;
    }
    const JsonVariantConst r = d["r"];
    if (!r.is<int>()) {
        s.error = "malformed";
        return s;
    }
    const int value = r.as<int>();
    // Range-check the signed value first: negating INT_MIN is undefined.
    const bool inRange = (value >= kMinLimitA && value <= kMaxLimitA) ||
                         (value <= -kMinLimitA && value >= -kMaxLimitA);
    if (!inRange) {
        s.error = "out_of_range";
        return s;
    }
    s.activation = value > 0 ? Activation::Enabled : Activation::Disabled;
    s.limitA = value > 0 ? value : -value;   // exact magnitude, never clamped
    s.error = nullptr;
    return s;
}

bool writeAcknowledged(const String& reply) {
    JsonDocument d;
    if (!replyObject(reply, d)) return false;
    const JsonVariantConst r = d["r"];
    return r.is<int>() && r.as<int>() == 0;
}

bool parseRequest(const char* payload, Request& out) {
    if (!payload) return false;
    if (strcasecmp(payload, "read") == 0) out = Request::Read;
    else if (strcasecmp(payload, "enable") == 0) out = Request::Enable;
    else if (strcasecmp(payload, "disable") == 0) out = Request::Disable;
    else return false;
    return true;
}

const char* requestName(Request request) {
    switch (request) {
    case Request::Read: return "read";
    case Request::Enable: return "enable";
    case Request::Disable: return "disable";
    }
    return "read";
}

Sample current(const Sample& cached, bool connected, uint32_t link) {
    if (!cached.known()) return cached;
    if (!connected || cached.link != link) {
        Sample s;
        s.error = connected ? "stale_link" : "ble_disconnected";
        return s;
    }
    return cached;
}

bool satisfies(Request request, const Sample& sample) {
    if (!sample.known()) return false;
    if (request == Request::Enable) return sample.activation == Activation::Enabled;
    if (request == Request::Disable) return sample.activation == Activation::Disabled;
    return false;
}

int writeValue(Request request, const Sample& fresh) {
    if (request == Request::Read || !fresh.known() || satisfies(request, fresh)) return 0;
    return request == Request::Enable ? fresh.limitA : -fresh.limitA;
}

Result verify(int written, bool writeAck, const Sample& after,
              uint64_t writeSentAt, uint32_t writeLink) {
    const bool fresh = after.known() && after.link == writeLink &&
        after.uptimeMs >= writeSentAt;
    if (!writeAck) return {Outcome::WriteFailed, "write_not_acknowledged"};
    if (!after.known()) return {Outcome::Unconfirmed, after.error ? after.error : "readback_unknown"};
    if (!fresh) return {Outcome::Unconfirmed, "stale_readback"};
    const Activation wanted = written > 0 ? Activation::Enabled : Activation::Disabled;
    if (written == 0 || written < -kMaxLimitA || written > kMaxLimitA ||
        after.activation != wanted)
        return {Outcome::Unconfirmed, "readback_mismatch"};
    // The exact magnitude written must come back (range-checked above).
    if (after.limitA != (written > 0 ? written : -written))
        return {Outcome::Unconfirmed, "limit_mismatch"};
    return {Outcome::Verified, nullptr};
}

String resultJson(Request request, const Result& result, int written,
                  const Sample& state, uint64_t now) {
    JsonDocument d;
    d["request"] = requestName(request);
    d["result"] = outcomeName(result.outcome);
    if (result.reason) d["reason"] = result.reason;
    else d["reason"] = nullptr;
    if (written) d["written"] = written;
    else d["written"] = nullptr;
    putState(d["power_boost"].to<JsonObject>(), state, now);
    String out;
    serializeJson(d, out);
    return out;
}

String rejectionJson(const char* request, const char* reason) {
    JsonDocument d;
    if (request) d["request"] = request;
    else d["request"] = nullptr;
    d["result"] = "rejected";
    d["reason"] = reason;
    d["written"] = nullptr;
    d["power_boost"] = nullptr;
    String out;
    serializeJson(d, out);
    return out;
}

String gatewayFields(const Sample& state, uint64_t now) {
    JsonDocument d;
    putState(d.to<JsonObject>(), state, now);
    // Legacy chg_power_boost is now the configured limit (amps), or null.
    String limit, activation, age;
    serializeJson(d["limit_a"], limit);
    serializeJson(d["state"], activation);
    serializeJson(d["age_ms"], age);
    String out = ",\"chg_power_boost\":";
    out += limit;
    out += ",\"chg_power_boost_state\":";
    out += activation;
    out += ",\"chg_power_boost_age_ms\":";
    out += age;
    return out;
}

}  // namespace wb_power_boost
