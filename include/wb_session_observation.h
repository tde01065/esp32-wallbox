#pragma once

#include <Arduino.h>
#include <stdint.h>

#include "wb_power_boost.h"

namespace wb_session_observation {

enum class Protocol { Unknown, MaxPlus, Zentri };
enum class Plug { Unknown, Connected, Disconnected };
enum class Lock { Unknown, Locked, Unlocked };
enum class Reason { Startup, BleConnected, BleDisconnected, MqttConnected, InvalidStatus, Status,
                    LockStatus, InvalidLock, Desired, PlugState, PowerBoost };

static const uint32_t kMaxStatusAgeMs = 30000;        // older r_dat: plug_state unknown
static const uint32_t kMaxChargerStatusAgeMs = 60000; // r_sta.charger_status for st 6
// PubSubClient buffer (wb_mqtt.cpp): the worst-case v2 observation plus its
// topic must fit (tests/native/desired_main.cpp "sizes").
static const uint16_t kMqttBufferBytes = 1280;

// Desired-state contract v2 projection (docs/desired-state-contract.md).
// Strings are static literals (or nullptr for JSON null).
struct Control {
    bool managed = false;
    char controller[33] = {};            // empty = null
    char adoption[9] = {};               // gateway adoption epoch (always present)
    uint32_t desiredSeq = 0;
    bool chargingAllowed = false;        // effective permission
    int currentLimitA = 0;               // 0 = null
    int64_t leaseRemainingMs = -1;       // -1 = null
    const char* desiredReason = "unmanaged";
    const char* execution = "unmanaged";
    const char* lastAction = nullptr;
    const char* lastActionResult = nullptr;
    bool hasLastAction = false;
    uint64_t lastActionUptimeMs = 0;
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
    bool statusStarted = false;  // wb_stop_guard::sessionStarted on this sample
    // Link-scoped projection of the cached r_hsh read, with its own sample time.
    wb_power_boost::Sample powerBoost;
    Control control;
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
    // MAX Pro application firmware 6.14.7: st 6 is resolved to a plug state
    // from a fresh r_sta charger_status (19 connected, 6 disconnected).
    void setLockedPlugMapping(bool enabled) { _lockedPlugMapping = enabled; }
    // Project the desired/execution state and Power Boost, and re-evaluate
    // sample age. Records an event only if a published value changes (the
    // lease countdown alone is not a change).
    void refresh(const Control& control, const wb_power_boost::Sample& boost, uint64_t now);
    Snapshot snapshot() const { return _snapshot; }

private:
    void _evaluate(uint64_t now);
    bool _lockedPlugMapping = false;
    int _rawPlugStatus = -1;  // st of the last valid sample, for the plug mapping
    Snapshot _snapshot;
};

String serialize(const Snapshot& snapshot, const char* bootId);

}  // namespace wb_session_observation
