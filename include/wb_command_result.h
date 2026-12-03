#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

// Correlated results for cmd/charging requests that carry a client id.
// Contract: docs/session-observation.md. A result reports queue admission and
// charger dispatch only; it never reports a physical outcome.
namespace wb_command_result {

constexpr size_t kMaxIdLength = 36;  // [A-Za-z0-9._-]

struct Request {
    const char* action = "";          // "start", "stop" or "resume"
    char id[kMaxIdLength + 1] = {};   // empty when absent or unusable
    const char* error = nullptr;      // why the request is rejected
};

// False for a payload that is not a JSON object (the unchanged plain form).
// A STOP is never rejected because of its id: it runs uncorrelated instead.
bool parseCharging(const char* payload, Request& out);

struct Dispatch {
    const char* result;  // "dispatched", "not_dispatched" or "failed"
    const char* reason;  // nullptr for "dispatched"
};
// reply: what the BLE task produced. committed: dispatch was committed. That
// precedes the BLE write, so it does not show that anything was transmitted.
Dispatch classify(const String& reply, bool committed);

// Fixed-vocabulary reason of a skip reply ("skipped"), else "not_sent".
const char* skipReason(const String& reply);

struct Position {
    const char* bootId;
    uint32_t linkEpoch;
    uint64_t uptimeMs;
    const char* resumeState;
};
String json(const char* id, const char* result, const char* reason, const Position& at);

}  // namespace wb_command_result
