#pragma once
#include <Arduino.h>
#include "bapi.h"
#include "wb_desired.h"
#include "wb_power_boost.h"
#include "wb_session_observation.h"
#include "wb_stop_guard.h"

#include <atomic>
#include <cassert>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

using TaskHandle_t = void*;
using SemaphoreHandle_t = std::mutex*;
static const int pdTRUE = 1;
static const uint32_t portMAX_DELAY = UINT32_MAX;
inline uint32_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
inline int xSemaphoreTake(SemaphoreHandle_t mutex, uint32_t) {
    mutex->lock();
    return pdTRUE;
}
inline void xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->unlock(); }
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::mutex(); }
extern uint64_t nativeNow;
inline uint32_t millis() { return static_cast<uint32_t>(nativeNow); }
inline void vTaskDelay(uint32_t ms) { nativeNow += ms; }
inline void delay(uint32_t ms) { nativeNow += ms; }
// Deterministic stand-in for the hardware RNG (adoption epochs).
inline uint32_t esp_random() {
    static uint32_t next = 0xa0000000u;
    return ++next;
}

class WallboxBLE;
int xQueueSend(WallboxBLE* queue, const void* req, uint32_t);
int xQueueReceive(WallboxBLE* queue, void* req, uint32_t);

// Only transport, clock, and FreeRTOS primitives are faked. The production
// charge-control, desired-state, session and Power Boost methods are compiled
// unchanged (member names and signatures mirror include/wb_ble.h).
class WallboxBLE {
public:
    enum class ReplyMode : uint8_t { FIRE_AND_FORGET, WAKE_WAITER, MQTT_PUBLISH, WAKE_AND_MQTT };
    struct BleReq {
        uint32_t reqId;
        char met[16];
        char par[192];
        ReplyMode replyMode;
        TaskHandle_t waiter;
        uint32_t bapiTimeoutMs;
    };
    uint32_t enqueueRequest(const char* met, const char* par = "null",
                           ReplyMode mode = ReplyMode::FIRE_AND_FORGET,
                           TaskHandle_t waiter = nullptr, uint32_t timeout = 0);
    bool startStopRedundant(bool wantStart) { return wantStart && charging; }
    void setDesiredManaged(bool managed);
    wb_desired::Outcome applyDesired(const wb_desired::Message& msg);
    bool chargeManaged();
    static bool isChargeMethod(const char* met);
    static const char* managedReply() {
        return "{\"error\":\"managed\",\"message\":\"charging is managed by cmd/desired\"}";
    }
    void setSessionBootId(const char* bootId);
    bool copySessionObservation(wb_session_observation::Snapshot& out);
    bool invalidateSessionObservation(wb_session_observation::Snapshot& out);
    wb_power_boost::Sample powerBoost();
    String powerBoostStatusFields();

    // ---- production private members (public here for the tests) ----
    bool _recentlySent(wb_stop_guard::Kind kind) const;
    String _sendChargeGuarded(const char* par, uint32_t timeoutMs);
    static uint64_t _chargeNowMs() { return nativeNow; }
    bool _chargeTransportConnected() const { return connected; }
    enum class ChargeOrigin : uint8_t { Legacy, ExecutorPositive, ExecutorNegative };
    ChargeOrigin _chargeOrigin = ChargeOrigin::Legacy;
    int _positiveCurrentA = 0;
    bool _commitChargeDispatch(const char* met, const char* par, bool transportConnected);
    struct PolledStatus {
        String status;
        String observation;
        uint64_t observedAt = 0;
    };
    PolledStatus _readPolledStatus();
    String _executePowerBoostRequest(const BleReq& req);
    wb_power_boost::Sample _readPowerBoost();
    void _storePowerBoost(const wb_power_boost::Sample& sample);
    void _desiredTick();
    void _runDesiredExecutor();
    String _executeDesired(wb_desired::Action action, int currentA, bool& committed);
    wb_session_observation::Control _desiredControl();
    wb_desired::State _desired;
    std::atomic<bool> _managedMirror{false};
    wb_desired::Memory _execMemory;
    std::atomic<bool> _desiredWake{false};
    bool _desiredAllowedSeen = false;
    wb_desired::Execution _execution = wb_desired::Execution::Unmanaged;
    wb_desired::Action _lastAction = wb_desired::Action::None;
    wb_desired::ActionResult _lastActionResult = wb_desired::ActionResult::None;
    uint64_t _lastActionAt = 0;
    std::mutex admission;
    SemaphoreHandle_t _reqAdmissionMutex = &admission;
    bool _chargeWriteCommitted = false;
    void _observeSessionLink();
    void _observeSessionStatus(const String& status, uint64_t sampledAt);
    void _observeSessionLock(const String& realtime);
    void _refreshSessionObservation();
    wb_session_observation::Tracker _sessionObservation;
    char _sessionBootId[33] = {};
    uint32_t _statusPollMs = 10000;
    String _cachedStatusJson;
    bool _isZentri = false;
    String _chgProject = "pulsar-max";
    String _chgAppFw = "6.14.7";
    uint32_t _lastStopSentMs = 0;
    uint32_t _lastStartSentMs = 0;
    bool _lastStopSentValid = false;
    bool _lastStartSentValid = false;
    bool _mqttPubEnabled = false;
    std::mutex cache;
    SemaphoreHandle_t _cacheMutex = &cache;
    wb_power_boost::Sample _powerBoostSample;
    std::atomic<uint32_t> _bleLinkSerial{1};
    WallboxBLE* _reqQueue = this;
    uint32_t _nextReqId = 1;

    // ---- fakes ----
    bool connected = true;
    bool isConnected() const { return connected; }
    bool paused = false;
    bool charging = false;
    bool plus = false;
    bool schedulePaused() const { return paused; }
    bool isCharging() const { return charging; }
    bool isPlusCommandFamily() const { return plus; }
    String chargerProject() const { return plus ? "pulsar-plus" : "pulsar-max"; }
    String inferredModel() const { return plus ? "plus" : "max"; }
    String chargerAppFirmware() const { return _chgAppFw; }
    int maxCurrentCeiling() const { return 32; }
    // r_sta read after a lock write (production: _pollRealtime).
    void _pollRealtime() {
        const String resp = _sendCommandDirect(bapi::MET_GET_REALTIME, "null", 5000);
        _observeSessionLock(resp);
    }

    std::deque<BleReq> queue;
    bool queueFull = false;

    struct ExpectedIO {
        String met;
        String par;
        String reply;
        std::function<void()> during;
    };
    std::deque<ExpectedIO> expected;
    std::vector<std::pair<String, String>> wire;
    std::function<void()> beforeCommit;
    void expect(const char* met, const char* par, const char* reply,
                std::function<void()> during = {}) {
        expected.push_back({met, par, reply, during});
    }
    String _sendCommandDirect(const char* met, const char* par, uint32_t = 5000) {
        if (isChargeMethod(met)) {
            if (beforeCommit) {
                auto hook = std::move(beforeCommit);
                beforeCommit = {};
                hook();
            }
            if (!_commitChargeDispatch(met, par, connected)) return "";
        }
        if (expected.empty()) {
            std::fprintf(stderr, "unexpected BAPI %s %s\n", met, par);
            assert(false);
        }
        const ExpectedIO next = expected.front();
        expected.pop_front();
        if (next.met != met || next.par != par) {
            std::fprintf(stderr, "expected %s %s, got %s %s\n",
                         next.met.c_str(), next.par.c_str(), met, par);
            assert(false);
        }
        wire.emplace_back(met, par);
        nativeNow += 1;   // a BLE exchange takes time: replies are later than the request
        if (next.during) next.during();
        return next.reply;
    }
    std::vector<String> publications;
    void _enqueueMqttPub(const String&, std::shared_ptr<String> body) {
        publications.push_back(*body);
    }
    // One status poll as production _pollStatus does it (minus caching/meter).
    void poll(const char* status) {
        // The poll read comes first; expectations queued before it follow.
        expected.push_front({bapi::MET_GET_STATUS, "null", status, {}});
        PolledStatus p = _readPolledStatus();
        if (!p.status.isEmpty()) _cachedStatusJson = p.status;
        _observeSessionLink();
        if (_chargeTransportConnected()) _observeSessionStatus(p.observation, p.observedAt);
        _runDesiredExecutor();
    }
    bool _takeNextRequest(BleReq& req) { return xQueueReceive(this, &req, 0) == pdTRUE; }
    // Production queue drain for one request (charge path only).
    String drain() {
        BleReq req;
        assert(xQueueReceive(this, &req, 0) == pdTRUE);
        if (isChargeMethod(req.met) && chargeManaged()) return managedReply();
        if (wb_stop_guard::kindOf(req.met, req.par) != wb_stop_guard::Kind::None)
            return _sendChargeGuarded(req.par, 5000);
        _chargeOrigin = ChargeOrigin::Legacy;
        return _sendCommandDirect(req.met, req.par, 5000);
    }
};

inline int xQueueSend(WallboxBLE* queue, const void* req, uint32_t) {
    if (queue->queueFull || queue->queue.size() >= 6) return 0;
    queue->queue.push_back(*static_cast<const WallboxBLE::BleReq*>(req));
    return pdTRUE;
}
inline int xQueueReceive(WallboxBLE* queue, void* req, uint32_t) {
    if (queue->queue.empty()) return 0;
    *static_cast<WallboxBLE::BleReq*>(req) = queue->queue.front();
    queue->queue.pop_front();
    return pdTRUE;
}

extern WallboxBLE wallboxBLE;
