#pragma once

#include <Arduino.h>
#include <stdint.h>

#include "wb_power_boost.h"

namespace wb_session_observation {

enum class Protocol { Unknown, MaxPlus, Zentri };
enum class Plug { Unknown, Connected, Disconnected };
enum class Lock { Unknown, Locked, Unlocked };
enum class Reason { Startup, BleConnected, BleDisconnected, MqttConnected, InvalidStatus, Status,
                    LockStatus, InvalidLock, Readiness, PowerBoost };

// The admission side of START readiness, taken from the gateway's own command
// admission state (WallboxBLE::_commandGate). Strings are static literals.
struct CommandGate {
    const char* block = "ble_disconnected";  // why a START would be refused, or nullptr
    const char* resumeState = "idle";        // resume guard name()
    bool recoveryRequired = false;
    uint32_t maxStatusAgeMs = 30000;         // oldest r_dat that supports readiness
};

struct Snapshot {
    uint64_t sequence = 0;
    uint64_t uptimeMs = 0;
    uint32_t linkEpoch = 0;
    bool bleConnected = false;
    Plug plug = Plug::Unknown;
    Reason reason = Reason::Startup;
    bool hasStatus = false;
    int status = 0;
    uint64_t statusUptimeMs = 0;
    bool hasPower = false;
    float powerKw = 0;
    bool hasUsid = false;
    uint32_t usid = 0;
    bool hasSessionMarker = false;
    uint64_t sessionMarker = 0;
    Lock lock = Lock::Unknown;
    uint64_t lockUptimeMs = 0;
    bool hasChargerStatus = false;
    int chargerStatus = 0;
    uint64_t chargerStatusUptimeMs = 0;
    Protocol protocol = Protocol::Unknown;
    // From the same r_dat sample as `status` (statusUptimeMs).
    bool hasConfiguredCurrent = false;
    int configuredCurrentA = 0;
    bool hasPhaseCurrent[3] = {};
    uint16_t phaseDeciAmps[3] = {};
    bool statusStarted = false;  // the stop guard would not send a START on this sample
    // Link-scoped projection of the cached r_hsh read, with its own sample time.
    wb_power_boost::Sample powerBoost;
    // Advisory START readiness; admission is still enforced at execution.
    bool startReady = false;
    const char* startBlock = "ble_disconnected";  // nullptr when startReady
    const char* resumeState = "idle";
    bool recoveryRequired = false;
};

class Tracker {
public:
    void link(bool connected, uint64_t now);
    void invalidate(Reason reason, uint64_t now);
    // sampledAt is when the r_dat reply was received; it may precede now.
    void status(const String& json, Protocol protocol, uint64_t sampledAt, uint64_t now);
    void status(const String& json, Protocol protocol, uint64_t now) {
        status(json, protocol, now, now);
    }
    void lockStatus(const String& json, uint64_t now);
    // Admission state to use for the next sample event. Records no event.
    void gate(const CommandGate& gate) { _gate = gate; }
    // Re-evaluate readiness (including sample age) and project Power Boost.
    // Records an event only if the published values change; never touches a
    // source sample or its timestamp.
    void refresh(const CommandGate& gate, const wb_power_boost::Sample& boost, uint64_t now);
    Snapshot snapshot() const { return _snapshot; }

private:
    void _evaluate(uint64_t now);
    CommandGate _gate;
    Snapshot _snapshot;
};

String serialize(const Snapshot& snapshot, const char* bootId);

}  // namespace wb_session_observation
