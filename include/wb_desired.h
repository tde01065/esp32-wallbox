#pragma once
// Desired-state contract v2 (docs/desired-state-contract.md): Home Assistant
// owns charging policy and publishes {charging_allowed, current_limit_a} with
// controller/seq/lease metadata on <base>/cmd/desired. This module is the pure,
// host-testable part: payload validation, acceptance, the lease, effective
// permission and the executor's one-action-per-cycle decision. The BLE task
// glue (wb_charge_control.cpp) only reads charger state and performs the
// chosen write.

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

namespace wb_desired {

// ASSUMPTION (not a guarantee): a written w_cha toggle takes effect within this
// time or never (one START was observed ~59 s late). No second toggle in the
// same direction is written before it, and then only on a fresh sample taken
// after it.
static const uint32_t kToggleSettleMs = 90000;
static const uint32_t kCurrentRetryMs = 15000;
static const uint32_t kLockRetryMs = 30000;
static const uint32_t kMaxStatusAgeMs = 30000;  // older r_dat: no positive action
static const size_t kControllerMax = 32;
static const size_t kAdoptionLen = 8;           // gateway-issued epoch, lowercase hex

enum class Kind : uint8_t { None, Deny, Allow, Release };
enum class Result : uint8_t { Accepted, Ignored, Rejected };
enum class Reason : uint8_t { None, Invalid, Stale, ControllerMismatch, AdoptionMismatch };
enum class DesiredReason : uint8_t {
    Unmanaged, Allowed, Denied, LeaseExpired, NoController, Releasing, Released
};

struct Message {
    Kind kind = Kind::None;
    char controller[kControllerMax + 1] = {};
    uint32_t seq = 0;
    int currentA = 0;
    uint32_t leaseS = 0;
    char adoption[kAdoptionLen + 1] = {};      // empty = absent
};

// Only `managed` survives a reboot (NVS); the rest is RAM.
struct State {
    bool managed = false;
    char controller[kControllerMax + 1] = {};  // empty = none
    uint32_t seq = 0;
    Kind kind = Kind::None;                     // last accepted kind (a revoked allow is Deny)
    int currentA = 0;
    uint64_t leaseUntilMs = 0;
    bool releasing = false;                     // release accepted, hand-back not yet verified
    bool released = false;                      // unmanaged by a verified release
    bool leaseExpired = false;                  // adoption ended by an expired lease
    char adoption[kAdoptionLen + 1] = {};       // current epoch; renewed at boot, adoption, release, lease expiry
};

struct Outcome {
    Result result = Result::Rejected;
    Reason reason = Reason::Invalid;
    char adoption[kAdoptionLen + 1] = {};       // gateway epoch after the message
};

struct Permission {
    bool allowed = false;
    int currentA = 0;                // 0 when not allowed
    int64_t leaseRemainingMs = -1;   // -1 = null (no allow lease)
    DesiredReason reason = DesiredReason::Unmanaged;
};

// False on malformed JSON, wrong v or any field outside the contract.
// ceilingA: the charger's maximum current (current_limit_a must not exceed it).
bool parse(const char* payload, size_t len, int ceilingA, Message& out);
// `random` seeds a new adoption epoch (esp_random on the gateway).
State boot(bool persistedManaged, uint32_t random);
// An expired allow lease ends the adoption: controller cleared, seq 0, new
// epoch (random). Messages carrying the old epoch can then never restore
// permission. Returns true if it expired now. Also applied by accept().
bool expireLease(State& state, uint64_t nowMs, uint32_t random);
// Any deny revokes the permission, whatever the outcome. random: the epoch
// drawn if this message adopts a controller or the lease has expired.
Outcome accept(State& state, const Message& msg, uint64_t nowMs, uint32_t random);
// Verified release: unmanaged, controller cleared, seq 0, new epoch.
void completeRelease(State& state, uint32_t random);
Permission permission(const State& state, uint64_t nowMs);
// <base>/response/desired body. msg is the parsed message (controller/seq are
// echoed), or nullptr when the payload was invalid (both null).
String responseJson(const Outcome& outcome, const Message* msg);

const char* resultName(Result r);
const char* reasonName(Reason r);          // nullptr for Reason::None
const char* desiredReasonName(DesiredReason r);

// ---- Executor ----

enum class Action : uint8_t { None, SetCurrent, Lock, Unlock, Stop, Start, Resume };
enum class Execution : uint8_t {
    Unmanaged, Idle, Applying, StartUnconfirmed, StopUnconfirmed,
    CannotStopQueued, BleDisconnected, StatusStale, CurrentUnconfirmed
};
enum class ActionResult : uint8_t { None, Acknowledged, Unacknowledged, NotSent };

// One charger observation (from the session observation tracker).
struct Observation {
    bool bleConnected = false;
    bool hasStatus = false;
    uint64_t statusAtMs = 0;    // receipt time of the r_dat sample
    int status = -1;            // r_dat.st
    bool started = false;       // wb_stop_guard::sessionStarted on that sample
    bool hasCurrent = false;
    int currentA = 0;           // r_dat.cur (configured limit), same sample as status
    int lock = -1;              // r_sta.lock_status: -1 unknown, 0, 1
    bool overridePaused = false;  // manual/schedule override (resume = s_cmode)
};

// What the executor wrote, and when (BLE task only).
struct Memory {
    bool stopValid = false;      // STOP written, outcome not yet resolved
    uint64_t stopAt = 0;
    bool startValid = false;     // START/resume written, charging not yet observed
    uint64_t startAt = 0;
    bool lockValid = false;
    bool lockWritten = false;    // direction of the last lock write (true = lock)
    uint64_t lockAt = 0;
    bool currentValid = false;   // pacing only: a written current is never evidence
    uint64_t currentAt = 0;      // completion of the last current write
    int currentWrittenA = 0;
};

struct Decision {
    Action action = Action::None;
    Execution execution = Execution::Idle;
};

// Fold a sample into the memory. Only samples received after a write count.
void observe(Memory& memory, const Observation& obs);
// Positive actions (UNLOCK/START/resume) need obs.currentA == the limit from a
// fresh sample taken after the last current write; the glue re-checks that
// limit against the latest permission at the dispatch commitment.
// Under deny, Idle with no action means the hand-back may complete (release).
Decision decide(bool managed, const Permission& permission, const Observation& obs,
                const Memory& memory, uint64_t nowMs);
// Record a write that may have reached the charger (acknowledged or not).
void recordWrite(Memory& memory, Action action, int currentA, uint64_t nowMs);
// Queued/waiting statuses: active, but not started; a toggle cannot cancel them.
bool queuedStatus(int st);

const char* actionName(Action a);          // nullptr for Action::None
const char* executionName(Execution e);
const char* actionResultName(ActionResult r);  // nullptr for ActionResult::None
// Acknowledged = valid reply without an error; empty/error = Unacknowledged.
ActionResult classifyReply(const String& reply, bool committed);

}  // namespace wb_desired
