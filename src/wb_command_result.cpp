#include "wb_command_result.h"
#include "wb_resume_guard.h"

#include <ArduinoJson.h>
#include <cstring>

namespace wb_command_result {

namespace {

bool validId(const char* id) {
    const size_t length = strlen(id);
    if (length == 0 || length > kMaxIdLength) return false;
    return strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                      "0123456789._-") == length;
}

}  // namespace

bool parseCharging(const char* payload, Request& out) {
    out = Request();
    if (!payload) return false;
    const char* p = payload;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p != '{') return false;
    JsonDocument d;
    if (deserializeJson(d, p) != DeserializationError::Ok || !d.is<JsonObject>()) {
        out.error = "invalid_payload";
        return true;
    }
    const char* id = d["id"].is<const char*>() ? d["id"].as<const char*>() : nullptr;
    const bool usable = id && validId(id);
    if (usable) strncpy(out.id, id, kMaxIdLength);
    const char* action = d["action"].is<const char*>() ? d["action"].as<const char*>() : "";
    if (strcmp(action, "stop") == 0) {
        out.action = "stop";
        return true;
    }
    if (strcmp(action, "start") == 0) out.action = "start";
    else if (strcmp(action, "resume") == 0) out.action = "resume";
    else out.error = "unknown_action";
    if (!out.error && !d["id"].isUnbound() && !usable) out.error = "invalid_id";
    return true;
}

const char* skipReason(const String& reply) {
    // A fixed vocabulary, so the returned pointer outlives the parsed reply.
    static const char* const kReasons[] = {
        "already-started", "not-charging", "not-paused", "already-in-target-state",
        "cancelled-by-stop-or-reconciliation", "interlocked-at-admission",
    };
    JsonDocument d;
    if (deserializeJson(d, reply) == DeserializationError::Ok &&
        d["skipped"].is<const char*>()) {
        for (const char* reason : kReasons)
            if (strcmp(d["skipped"].as<const char*>(), reason) == 0) return reason;
    }
    return "not_sent";
}

Dispatch classify(const String& reply, bool committed) {
    if (committed) {
        if (wb_resume_guard::commandAccepted(reply)) return {"dispatched", nullptr};
        return {"failed", "unacknowledged"};
    }
    JsonDocument d;
    // A guard reply names the interlock state that kept the write back.
    if (deserializeJson(d, reply) == DeserializationError::Ok &&
        d["resume"].is<const char*>())
        return {"not_dispatched", "interlock"};
    return {"not_dispatched", skipReason(reply)};
}

String json(const char* id, const char* result, const char* reason, const Position& at) {
    JsonDocument d;
    if (id && id[0]) d["command_id"] = id;
    else d["command_id"] = nullptr;
    d["result"] = result;
    if (reason) d["reason"] = reason;
    else d["reason"] = nullptr;
    d["resume_state"] = at.resumeState;
    if (at.bootId && at.bootId[0]) d["boot_id"] = at.bootId;
    else d["boot_id"] = nullptr;
    d["link_epoch"] = at.linkEpoch;
    d["uptime_ms"] = at.uptimeMs;
    String out;
    serializeJson(d, out);
    return out;
}

}  // namespace wb_command_result
