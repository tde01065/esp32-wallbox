// Connects the session observation (wb_session_observation.h) to the BLE
// task's state: samples, command admission, Power Boost and command results.
// Lock order: _cacheMutex before _reqAdmissionMutex.
#include "wb_ble.h"

#include <cstdio>
#include <memory>

// The admission side of START readiness: the checks enqueueRequest and
// _sendChargeGuarded apply, read from their own state.
wb_session_observation::CommandGate WallboxBLE::_commandGate() {
    wb_session_observation::CommandGate gate;
    const uint32_t threePolls = 3 * _statusPollMs;
    if (threePolls > gate.maxStatusAgeMs) gate.maxStatusAgeMs = threePolls;
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    gate.block = !isConnected() ? "ble_disconnected" : _positiveInterlock();
    if (!gate.block && _recentlySent(wb_stop_guard::Kind::Start)) gate.block = "recent_start";
    gate.resumeState = _resumeGuard.name();
    gate.recoveryRequired = _resumeGuard.recoveryRequired() ||
        _resumeGuard.state() == wb_resume_guard::Guard::State::RecoveryRequired;
    xSemaphoreGive(_reqAdmissionMutex);
    return gate;
}

void WallboxBLE::_refreshSessionObservation() {
    _sessionObservation.refresh(_commandGate(),
        wb_power_boost::current(_powerBoostSample, isConnected(), _bleLinkSerial.load()),
        _chargeNowMs());
}

void WallboxBLE::_observeSessionLink() {
    if (!_cacheMutex) return;
    const bool connected = _chargeTransportConnected();
    if (xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
        _sessionObservation.gate(_commandGate());
        _sessionObservation.link(connected, _chargeNowMs());
        xSemaphoreGive(_cacheMutex);
    }
}

void WallboxBLE::_observeSessionStatus(const String& status, uint64_t sampledAt) {
    if (!_cacheMutex) return;
    using wb_session_observation::Protocol;
    const String model = inferredModel();
    const Protocol protocol = _isZentri && _chgProject.length() == 0 ? Protocol::Zentri
        : (model == "max" || model == "plus") ? Protocol::MaxPlus
        : Protocol::Unknown;
    if (xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
        _sessionObservation.gate(_commandGate());
        _sessionObservation.status(status, protocol, sampledAt, _chargeNowMs());
        xSemaphoreGive(_cacheMutex);
    }
}

void WallboxBLE::_observeSessionLock(const String& realtime) {
    if (!_cacheMutex) return;
    if (xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
        _sessionObservation.gate(_commandGate());
        _sessionObservation.lockStatus(realtime, _chargeNowMs());
        xSemaphoreGive(_cacheMutex);
    }
}

bool WallboxBLE::copySessionObservation(wb_session_observation::Snapshot& out) {
    if (!_cacheMutex || xSemaphoreTake(_cacheMutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    _refreshSessionObservation();
    out = _sessionObservation.snapshot();
    xSemaphoreGive(_cacheMutex);
    return true;
}

bool WallboxBLE::invalidateSessionObservation(wb_session_observation::Snapshot& out) {
    if (!_cacheMutex || xSemaphoreTake(_cacheMutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    // Project current state first so that the invalidation is the event reported.
    _refreshSessionObservation();
    _sessionObservation.invalidate(wb_session_observation::Reason::MqttConnected, _chargeNowMs());
    out = _sessionObservation.snapshot();
    xSemaphoreGive(_cacheMutex);
    return true;
}

void WallboxBLE::setSessionBootId(const char* bootId) {
    if (!_cacheMutex || xSemaphoreTake(_cacheMutex, portMAX_DELAY) != pdTRUE) return;
    snprintf(_sessionBootId, sizeof(_sessionBootId), "%s", bootId);
    xSemaphoreGive(_cacheMutex);
}

String WallboxBLE::commandResultJson(const char* commandId, const char* result,
                                     const char* reason) {
    char bootId[sizeof(_sessionBootId)] = {};
    uint32_t linkEpoch = 0;
    if (_cacheMutex && xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
        snprintf(bootId, sizeof(bootId), "%s", _sessionBootId);
        linkEpoch = _sessionObservation.snapshot().linkEpoch;
        xSemaphoreGive(_cacheMutex);
    }
    return wb_command_result::json(commandId, result, reason,
        {bootId, linkEpoch, _chargeNowMs(), _resumeGuard.name()});
}

void WallboxBLE::_reportCommandResult(const char* commandId, const String& reply, bool committed) {
    const wb_command_result::Dispatch outcome = wb_command_result::classify(reply, committed);
    if (_mqttPubEnabled)
        _enqueueMqttPub("charging", std::make_shared<String>(
            commandResultJson(commandId, outcome.result, outcome.reason)));
}
