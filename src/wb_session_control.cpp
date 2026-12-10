// Connects the session observation (wb_session_observation.h) to the BLE
// task's state: samples, desired state/execution and Power Boost.
// Lock order: _cacheMutex before _reqAdmissionMutex.
#include "wb_ble.h"

#include <cstdio>

// Desired/execution projection for session_observation v2. Caller holds
// _cacheMutex (the reported execution fields live under it).
wb_session_observation::Control WallboxBLE::_desiredControl() {
    wb_session_observation::Control c;
    const uint64_t now = _chargeNowMs();
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    const wb_desired::State desired = _desired;
    xSemaphoreGive(_reqAdmissionMutex);
    const wb_desired::Permission perm = wb_desired::permission(desired, now);
    c.managed = desired.managed;
    snprintf(c.controller, sizeof(c.controller), "%s", desired.controller);
    snprintf(c.adoption, sizeof(c.adoption), "%s", desired.adoption);
    c.desiredSeq = desired.seq;
    c.chargingAllowed = perm.allowed;
    c.currentLimitA = perm.currentA;
    c.leaseRemainingMs = perm.leaseRemainingMs;
    c.desiredReason = wb_desired::desiredReasonName(perm.reason);
    const auto snap = _sessionObservation.snapshot();
    const bool stale = !snap.hasStatus || now - snap.statusUptimeMs > wb_desired::kMaxStatusAgeMs;
    c.execution = !desired.managed ? "unmanaged"
        : !isConnected() ? "ble_disconnected"
        : stale ? "status_stale"
        : wb_desired::executionName(_execution);
    c.hasLastAction = _lastAction != wb_desired::Action::None;
    c.lastAction = wb_desired::actionName(_lastAction);
    c.lastActionResult = wb_desired::actionResultName(_lastActionResult);
    c.lastActionUptimeMs = _lastActionAt;
    return c;
}

void WallboxBLE::_refreshSessionObservation() {
    _sessionObservation.refresh(_desiredControl(),
        wb_power_boost::current(_powerBoostSample, isConnected(), _bleLinkSerial.load()),
        _chargeNowMs());
}

void WallboxBLE::_observeSessionLink() {
    if (!_cacheMutex) return;
    const bool connected = _chargeTransportConnected();
    if (xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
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
    // Verified only on MAX Pro application firmware 6.14.7 (docs/session-observation.md).
    const bool lockedPlugMapping = model == "max" && chargerAppFirmware() == "6.14.7";
    if (xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
        _sessionObservation.setLockedPlugMapping(lockedPlugMapping);
        _sessionObservation.status(status, protocol, sampledAt, _chargeNowMs());
        xSemaphoreGive(_cacheMutex);
    }
}

void WallboxBLE::_observeSessionLock(const String& realtime) {
    if (!_cacheMutex) return;
    if (xSemaphoreTake(_cacheMutex, portMAX_DELAY) == pdTRUE) {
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
