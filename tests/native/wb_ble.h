#pragma once
#include <Arduino.h>
#include "bapi.h"
#include "wb_command_result.h"
#include "wb_power_boost.h"
#include "wb_resume_guard.h"
#include "wb_session_observation.h"
#include "wb_stop_guard.h"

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
extern uint64_t nativeNow;
inline uint32_t millis() { return static_cast<uint32_t>(nativeNow); }
inline void vTaskDelay(uint32_t ms) { nativeNow += ms; }
inline void delay(uint32_t ms) { nativeNow += ms; }

class WallboxBLE;
int xQueueSend(WallboxBLE* queue, const void* req, uint32_t);
int xQueueReceive(WallboxBLE* queue, void* req, uint32_t);

// Only transport, clock, and FreeRTOS primitives are faked. The production
// enqueueRequest and charge-control methods are compiled unchanged.
class WallboxBLE {
public:
    enum class ReplyMode : uint8_t { FIRE_AND_FORGET, WAKE_WAITER, MQTT_PUBLISH, WAKE_AND_MQTT };
    struct BleReq {
        uint32_t reqId;
        char met[16];
        char par[192];
        char commandId[wb_command_result::kMaxIdLength + 1];
        ReplyMode replyMode;
        TaskHandle_t waiter;
        uint64_t enqueuedAt;
        uint32_t chargeGeneration;
        bool blockedPositive;
        bool stopDeferred;
        uint32_t bapiTimeoutMs;
    };
    uint32_t enqueueRequest(const char* met, const char* par = "null",
                           ReplyMode mode = ReplyMode::FIRE_AND_FORGET,
                           TaskHandle_t waiter = nullptr, uint32_t timeout = 0,
                           const char* commandId = nullptr);
    String _runChargeRequest(const BleReq& req, uint32_t timeoutMs);
    const char* _positiveInterlock() const;
    bool _recentlySent(wb_stop_guard::Kind kind) const;
    wb_session_observation::CommandGate _commandGate();
    void _reportCommandResult(const char* commandId, const String& reply, bool committed);
    String commandResultJson(const char* commandId, const char* result, const char* reason);
    void setSessionBootId(const char* bootId);
    bool copySessionObservation(wb_session_observation::Snapshot& out);
    bool invalidateSessionObservation(wb_session_observation::Snapshot& out);
    void _observeSessionLink();
    void _observeSessionStatus(const String& status, uint64_t sampledAt);
    void _observeSessionLock(const String& realtime);
    void _refreshSessionObservation();
    wb_session_observation::Tracker _sessionObservation;
    char _sessionBootId[33] = {};
    uint32_t _statusPollMs = 10000;
    String _executeChargeRequest(const BleReq& req, uint32_t timeoutMs);
    String _sendChargeGuarded(const char* par, uint32_t timeoutMs, bool deferred = false);
    String _resumeCharging(uint32_t timeoutMs);
    String _reconcileResume();
    struct PolledStatus {
        String status;
        String observation;
        uint64_t observedAt = 0;
    };
    PolledStatus _readPolledStatus();
    String _cachedStatusJson;
    void _observeResume(const String& status);
    void _observeResumePolicy(const String& fresh);
    void _reportResumeState(bool force = false);
    bool _chargeCancelled() const { return _executingGeneration != _chargeGeneration.load(); }
    static uint64_t _chargeNowMs() { return nativeNow; }
    bool _chargeTransportConnected() const { return connected; }
    bool _positiveExpired() const { return _chargeNowMs() - _executingEnqueuedAt >= kPositiveValidityMs; }
    bool _positiveInvalid() const { return _chargeCancelled() || _positiveExpired() || !isConnected(); }
    bool _commitChargeDispatch(const char* met, const char* par, bool transportConnected);
    bool _takeNextRequest(BleReq& req);
    void _finishPriorityStop();
    void _invalidateChargeRequestsOnDisconnect();
    void _chargeReconnected();
    void _retainUnsentStop();
    wb_power_boost::Sample powerBoost();
    String powerBoostStatusFields();
    String _executePowerBoostRequest(const BleReq& req);
    wb_power_boost::Sample _readPowerBoost();
    void _storePowerBoost(const wb_power_boost::Sample& sample);

    bool connected = true;
    bool isConnected() const { return connected; }
    bool paused = false;
    bool charging = false;
    bool blocked = false;
    bool plus = false;
    bool schedulePaused() const { return paused; }
    bool isCharging() const { return charging; }
    bool chargingResumeBlocked() const { return blocked || _resumeGuard.blocksStart(); }
    bool startStopRedundant(bool start) const {
        return start && !chargingResumeBlocked() && charging;
    }
    bool isPlusCommandFamily() const { return plus; }
    String chargerProject() const { return plus ? "pulsar-plus" : "pulsar-max"; }
    String inferredModel() const { return plus ? "plus" : "max"; }
    int maxCurrentCeiling() const { return 32; }

    std::deque<BleReq> queue;
    bool queueFull = false;
    std::mutex admission;
    SemaphoreHandle_t _reqAdmissionMutex = &admission;
    WallboxBLE* _reqQueue = this;
    uint32_t _nextReqId = 1;
    std::atomic<uint32_t> _chargeGeneration{0};
    uint32_t _executingGeneration = 0;
    uint64_t _executingEnqueuedAt = 0;
    uint32_t _recoveryGeneration = 0;
    bool _chargeWriteCommitted = false;
    bool _stopAwaitingReconnect = false;
    bool _chargeLinkInvalidated = false;
    static const uint32_t kPositiveValidityMs = 15000;
    BleReq _priorityStop = {};
    std::atomic<bool> _priorityStopPending{false};
    bool _priorityStopInFlight = false;
    wb_resume_guard::Guard _resumeGuard;
    wb_resume_guard::Guard::State _reportedResumeState = wb_resume_guard::Guard::State::Idle;
    bool _isZentri = false;
    String _chgProject = "pulsar-max";
    uint32_t _lastStopSentMs = 0;
    std::atomic<uint32_t> _lastStartSentMs{0};
    bool _lastStopSentValid = false;
    std::atomic<bool> _lastStartSentValid{false};
    uint32_t _lastStatusPoll = 0;
    bool _mqttPubEnabled = false;
    std::mutex cache;
    SemaphoreHandle_t _cacheMutex = &cache;
    wb_power_boost::Sample _powerBoostSample;
    std::atomic<uint32_t> _bleLinkSerial{1};

    struct ExpectedIO {
        String met;
        String par;
        String reply;
        std::function<void()> during;
    };
    std::deque<ExpectedIO> expected;
    std::vector<std::pair<String, String>> wire;
    std::function<void()> beforeCommit;
    std::function<void()> afterCommit;
    void expect(const char* met, const char* par, const char* reply,
                std::function<void()> during = {}) {
        expected.push_back({met, par, reply, during});
    }
    String _sendCommandDirect(const char* met, const char* par, uint32_t) {
        if (wb_stop_guard::kindOf(met, par) != wb_stop_guard::Kind::None ||
            wb_resume_guard::isResumeCommand(met, par)) {
            if (beforeCommit) {
                auto hook = std::move(beforeCommit);
                beforeCommit = {};
                hook();
            }
            if (!_commitChargeDispatch(met, par, connected)) return "";
            if (afterCommit) {
                auto hook = std::move(afterCommit);
                afterCommit = {};
                hook();
            }
        }
        assert(!expected.empty());
        const ExpectedIO next = expected.front();
        expected.pop_front();
        assert(next.met == met && next.par == par);
        wire.emplace_back(met, par);
        if (next.during) next.during();
        return next.reply;
    }
    std::vector<String> publications;
    void _enqueueMqttPub(const String&, std::shared_ptr<String> body) {
        publications.push_back(*body);
    }
    String drain() {
        BleReq req;
        assert(_takeNextRequest(req));
        const String result = _executeChargeRequest(req, req.bapiTimeoutMs ? req.bapiTimeoutMs : 5000);
        if (wb_stop_guard::kindOf(req.met, req.par) == wb_stop_guard::Kind::Stop)
            _finishPriorityStop();
        return result;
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
