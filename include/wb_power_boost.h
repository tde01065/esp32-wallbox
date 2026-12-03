#pragma once

#include <Arduino.h>
#include <stdint.h>

// Typed Power Boost (DLM) control. See docs/CHARGER_QUIRKS.md §7 and
// docs/adr/0001-energy-manager-integration.md.
//
// Verified on one setup only (Pulsar MAX Pro, firmware 6.14.7): r_hsh returns
// +limit when DLM is enabled and -limit when disabled; w_hsh(+limit) enables
// and w_hsh(-limit) disables. Everything here is parsing and decision logic;
// the BLE sequence lives in wb_power_boost_control.cpp.
namespace wb_power_boost {

// Parser plausibility bounds for |r_hsh|, NOT verified charger capabilities.
// Only 16 A is physically verified (both signs). 6 A is the charging minimum
// (g_psh minI=6); 100 A leaves room above the 63 A an earlier MAX reading
// reported. A value outside the bounds, or 0, is unknown ("out_of_range"),
// never clamped; a write always reuses the exact magnitude that was read.
constexpr int kMinLimitA = 6;
constexpr int kMaxLimitA = 100;
// Per-BAPI timeout for each read/write in a typed request (read, write,
// readback: at most three round trips).
constexpr uint32_t kBapiTimeoutMs = 2000;
// Gateway-internal queue method. Never sent to the charger. Its par is a bare
// word, which the raw /bapi topic cannot produce (it serializes JSON).
constexpr const char* kQueueMethod = "gw_pboost";

enum class Activation : uint8_t { Unknown, Enabled, Disabled };
enum class Request : uint8_t { Read, Enable, Disable };

// One r_hsh read. limitA, uptimeMs and link are meaningful only when known().
struct Sample {
    Activation activation = Activation::Unknown;
    int limitA = 0;
    uint64_t uptimeMs = 0;       // gateway monotonic time the reply was received
    uint32_t link = 0;           // BLE connection serial the read was made on
    const char* error = "not_read";  // why the sample is unknown; nullptr when known
    bool known() const { return activation != Activation::Unknown; }
};

Sample parseRead(const String& reply, uint64_t now, uint32_t link);
// True only for a reply object with no error and "r": 0.
bool writeAcknowledged(const String& reply);
// Accepts "read", "enable" or "disable" (case-insensitive), nothing else.
bool parseRequest(const char* payload, Request& out);
const char* requestName(Request request);

// The cached sample as current evidence: unknown unless BLE is connected and
// the sample came from the current connection.
Sample current(const Sample& cached, bool connected, uint32_t link);

// Value to write for an enable/disable request given a fresh known read, or 0
// when no write is needed (already satisfied) or allowed (unknown / read).
int writeValue(Request request, const Sample& fresh);
// True if a known sample satisfies an enable/disable request.
bool satisfies(Request request, const Sample& sample);

enum class Outcome : uint8_t {
    Observed,     // read: fresh known state
    Unchanged,    // enable/disable already satisfied by a fresh read; no write
    Verified,     // write acknowledged and a post-write fresh read matches
    ReadFailed,   // no usable fresh read before writing; no write
    Preempted,    // a STOP or link loss arrived before the write; no write
    WriteFailed,  // write reply missing or not r:0 (readback still reported)
    Unconfirmed,  // write acknowledged but readback missing, stale or different
};
struct Result {
    Outcome outcome;
    const char* reason;   // nullptr for Observed/Unchanged/Verified
};

// Decide the outcome after writing `written` (signed w_hsh value). Verified
// only if the write was acknowledged and `after` was read after the write
// (uptimeMs >= writeSentAt) on the same connection, with the same activation
// AND exactly the same limit as written.
Result verify(int written, bool writeAck, const Sample& after,
              uint64_t writeSentAt, uint32_t writeLink);

String resultJson(Request request, const Result& result, int written,
                  const Sample& state, uint64_t now);
String rejectionJson(const char* request, const char* reason);
// Fields for the gateway status JSON (response/gateway, /api/status),
// starting with a comma.
String gatewayFields(const Sample& state, uint64_t now);

}  // namespace wb_power_boost
