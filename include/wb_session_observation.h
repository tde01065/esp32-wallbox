#pragma once

#include <Arduino.h>
#include <stdint.h>

namespace wb_session_observation {

enum class Protocol { Unknown, MaxPlus, Zentri };
enum class Plug { Unknown, Connected, Disconnected };
enum class Lock { Unknown, Locked, Unlocked };
enum class Reason { Startup, BleConnected, BleDisconnected, MqttConnected, InvalidStatus, Status,
                    LockStatus, InvalidLock };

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
};

class Tracker {
public:
    void link(bool connected, uint64_t now);
    void invalidate(Reason reason, uint64_t now);
    void status(const String& json, Protocol protocol, uint64_t now);
    void lockStatus(const String& json, uint64_t now);
    Snapshot snapshot() const { return _snapshot; }

private:
    Snapshot _snapshot;
};

String serialize(const Snapshot& snapshot, const char* bootId);

}  // namespace wb_session_observation
