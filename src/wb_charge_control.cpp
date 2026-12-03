#include "wb_ble.h"
#include "wb_log.h"
#include "wb_stop_guard.h"

#include <ArduinoJson.h>
#include <cstring>

namespace {
const char* cancelledReply() {
    return "{\"r\":null,\"skipped\":\"cancelled-by-stop-or-reconciliation\"}";
}
const char* expiredReply() {
    return "{\"error\":{\"code\":-1,\"message\":\"positive command expired or BLE disconnected; not sent\"}}";
}
}

uint32_t WallboxBLE::enqueueRequest(const char* met, const char* par,
                                    ReplyMode replyMode, TaskHandle_t waiter,
                                    uint32_t bapiTimeoutMs, const char* commandId) {
    if (!_reqQueue || !met || !_reqAdmissionMutex) {
        Log.println("[BLE] enqueueRequest: queue/admission not initialized");
        return 0;
    }
    if (xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY) != pdTRUE) {
        Log.printf("[BLE] enqueueRequest %s: admission busy\n", met);
        return 0;
    }
    BleReq req = {};
    do {
        req.reqId = __atomic_fetch_add(&_nextReqId, 1, __ATOMIC_RELAXED);
    } while (req.reqId == 0);
    strncpy(req.met, met, sizeof(req.met) - 1);
    if (par) strncpy(req.par, par, sizeof(req.par) - 1);
    if (commandId) strncpy(req.commandId, commandId, sizeof(req.commandId) - 1);
    req.replyMode = replyMode;
    req.waiter = waiter;
    req.enqueuedAt = _chargeNowMs();
    req.bapiTimeoutMs = bapiTimeoutMs;
    const auto kind = wb_stop_guard::kindOf(req.met, req.par);
    const bool positive = kind == wb_stop_guard::Kind::Start ||
        wb_resume_guard::isResumeCommand(req.met, req.par);
    const bool stop = kind == wb_stop_guard::Kind::Stop;
    const bool barrier = stop || strcmp(req.met, "gw_reconcile") == 0;
    if (positive && !isConnected()) {
        xSemaphoreGive(_reqAdmissionMutex);
        Log.printf("[BLE] enqueueRequest %s: BLE disconnected\n", met);
        return 0;
    }
    req.chargeGeneration = _chargeGeneration.load() + (barrier ? 1 : 0);
    req.stopDeferred = stop && !isConnected();
    req.blockedPositive = positive && _positiveInterlock() != nullptr;
    bool queued;
    if (stop) {
        // Even a duplicate STOP cancels older positive requests. Keep the
        // existing pending request rather than silently replacing its waiter.
        _chargeGeneration = req.chargeGeneration;
        _resumeGuard.stopAdmitted();
        queued = !_priorityStopPending;
        if (queued) {
            _priorityStop = req;
            _priorityStopPending = true;
        }
    } else {
        queued = xQueueSend(_reqQueue, &req, 0) == pdTRUE;
    }
    // Publish cancellation only after successful admission. The consumer takes
    // this same short lock before claiming a request, so it cannot outrun us.
    if (queued && barrier && !stop) _chargeGeneration = req.chargeGeneration;
    xSemaphoreGive(_reqAdmissionMutex);
    if (!queued) {
        Log.printf("[BLE] enqueueRequest %s: queue full, dropped\n", met);
        return 0;
    }
    return req.reqId;
}

// Shared by queue admission and advisory readiness; caller holds the
// admission lock.
const char* WallboxBLE::_positiveInterlock() const {
    const auto state = _resumeGuard.state();
    if (_resumeGuard.recoveryRequired() ||
        state == wb_resume_guard::Guard::State::RecoveryRequired) return "recovery_required";
    if (_priorityStopPending || _priorityStopInFlight || _resumeGuard.stopPending() ||
        state == wb_resume_guard::Guard::State::StopUnsent) return "stop_pending";
    if (_resumeGuard.blocksStart() ||
        state == wb_resume_guard::Guard::State::Charging) return "interlock";
    return nullptr;
}

bool WallboxBLE::_recentlySent(wb_stop_guard::Kind kind) const {
    const bool stop = kind == wb_stop_guard::Kind::Stop;
    const bool valid = stop ? _lastStopSentValid : static_cast<bool>(_lastStartSentValid);
    const uint32_t last = stop ? _lastStopSentMs : static_cast<uint32_t>(_lastStartSentMs);
    return valid && (millis() - last) <
        (stop ? wb_stop_guard::kRecentMs : wb_stop_guard::kRecentStartMs);
}

bool WallboxBLE::_takeNextRequest(BleReq& req) {
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    bool found;
    if (_priorityStopPending) {
        req = _priorityStop;
        _priorityStopPending = false;
        _priorityStopInFlight = true;
        found = true;
    } else {
        found = xQueueReceive(_reqQueue, &req, 0) == pdTRUE;
    }
    xSemaphoreGive(_reqAdmissionMutex);
    return found;
}

void WallboxBLE::_finishPriorityStop() {
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    _priorityStopInFlight = false;
    xSemaphoreGive(_reqAdmissionMutex);
}

void WallboxBLE::_invalidateChargeRequestsOnDisconnect() {
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    if (!_chargeLinkInvalidated) {
        ++_chargeGeneration;
        _chargeLinkInvalidated = true;
        _resumeGuard.discardSettledEvidence();
        if (_priorityStopPending) _priorityStop.stopDeferred = true;
    }
    xSemaphoreGive(_reqAdmissionMutex);
}

bool WallboxBLE::_commitChargeDispatch(const char* met, const char* par, bool transportConnected) {
    const auto kind = wb_stop_guard::kindOf(met, par);
    const bool positive = kind == wb_stop_guard::Kind::Start ||
        wb_resume_guard::isResumeCommand(met, par);
    if (kind == wb_stop_guard::Kind::None && !positive) return true;
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    const bool commit = transportConnected && isConnected() &&
        (!positive || (!_positiveInvalid() && !_resumeGuard.recoveryRequired()));
    if (commit) {
        _chargeWriteCommitted = true;
        if (positive) _resumeGuard.positiveCommitted();
    }
    xSemaphoreGive(_reqAdmissionMutex);
    return commit;
}

void WallboxBLE::_retainUnsentStop() {
    _resumeGuard.stopUnsent(millis());
    _stopAwaitingReconnect = true;
}

void WallboxBLE::_chargeReconnected() {
    if (!_stopAwaitingReconnect) return;
    _stopAwaitingReconnect = false;
    if (_resumeGuard.state() != wb_resume_guard::Guard::State::StopUnsent) return;
    if (_isZentri && _chgProject.length() == 0) {
        _resumeGuard.stopUnconfirmed(millis());
        return;
    }
    _resumeGuard.requestStop(millis());
}

String WallboxBLE::_executeChargeRequest(const BleReq& req, uint32_t timeoutMs) {
    const String resp = _runChargeRequest(req, timeoutMs);
    if (req.commandId[0]) _reportCommandResult(req.commandId, resp, _chargeWriteCommitted);
    return resp;
}

String WallboxBLE::_runChargeRequest(const BleReq& req, uint32_t timeoutMs) {
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    _executingGeneration = req.chargeGeneration;
    _executingEnqueuedAt = req.enqueuedAt;
    _chargeWriteCommitted = false;
    const bool cancelled = _chargeCancelled();
    xSemaphoreGive(_reqAdmissionMutex);
    const auto kind = wb_stop_guard::kindOf(req.met, req.par);
    const bool positive = kind == wb_stop_guard::Kind::Start ||
        wb_resume_guard::isResumeCommand(req.met, req.par);
    if (positive && (cancelled || req.blockedPositive)) {
        Log.printf("[BLE] %s suppressed: %s\n", req.met,
                   cancelled ? "superseded by stop/reconciliation" : "interlocked at admission");
        return cancelled ? cancelledReply()
            : "{\"r\":null,\"skipped\":\"interlocked-at-admission\"}";
    }
    if (positive && _positiveInvalid()) return expiredReply();
    if (strcmp(req.met, "gw_reconcile") == 0) {
        if (cancelled) return cancelledReply();
        if (strcmp(req.par, "\"confirmed\"") != 0)
            return "{\"error\":{\"code\":-1,\"message\":\"operator confirmation required\"}}";
        return _reconcileResume();
    }
    const String resp = kind != wb_stop_guard::Kind::None
        ? _sendChargeGuarded(req.stopDeferred ? (isPlusCommandFamily() ? "0" : "2") : req.par,
                             timeoutMs, req.stopDeferred)
        : _resumeCharging(timeoutMs);
    // A STOP admitted during a radio operation cannot revoke bytes already
    // sent. Retain its intent even if the next status still looks paused.
    if (positive && _chargeWriteCommitted && _chargeCancelled())
        _resumeGuard.requestStop(millis());
    return resp;
}

String WallboxBLE::_resumeCharging(uint32_t timeoutMs) {
    if (_positiveInvalid()) return _chargeCancelled() ? cancelledReply() : expiredReply();
    if (!_resumeGuard.begin(millis(), true)) {
        Log.printf("[BLE] s_cmode resume suppressed: %s\n", _resumeGuard.name());
        return _resumeGuard.reply();
    }
    const bool legacy = _isZentri && _chgProject.length() == 0;
    if (!legacy) {
        const String fresh = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 3000);
        const auto verdict = wb_stop_guard::decide(wb_stop_guard::Kind::Start, false, fresh, false);
        if (verdict == wb_stop_guard::Verdict::Unreadable) {
            _resumeGuard.complete("");
            Log.println("[BLE] resume not sent: fresh status unreadable");
            return _resumeGuard.reply();
        }
        if (wb_stop_guard::sessionCharging(fresh)) {
            // Never interrupt actual charging. st 2 alone does not establish
            // that an override cleared: attempt s_cmode and check its ACK.
            _resumeGuard.observe(fresh);
            Log.println("[BLE] resume skipped: fresh status confirms charging");
            return _resumeGuard.reply();
        }
    } else if (isCharging()) {
        _resumeGuard.cancelBeforeSend();
        return "{\"r\":null,\"skipped\":\"already-started\"}";
    }
    if (_lastStopSentValid) {
        const uint32_t since = millis() - _lastStopSentMs;
        if (since < wb_stop_guard::kSettleBeforeCmodeMs)
            vTaskDelay(pdMS_TO_TICKS(wb_stop_guard::kSettleBeforeCmodeMs - since));
    }
    if (_positiveInvalid()) {
        _resumeGuard.cancelBeforeSend();
        return _chargeCancelled() ? cancelledReply() : expiredReply();
    }
    Log.println("[BLE] resume requested; awaiting fresh policy/charging evidence, start toggles blocked");
    const String resp = _sendCommandDirect("s_cmode", "{\"mode\":0}", timeoutMs);
    if (!_chargeWriteCommitted) {
        _resumeGuard.cancelBeforeSend();
        return _chargeCancelled() ? cancelledReply() : expiredReply();
    }
    if (!_resumeGuard.complete(resp)) {
        Log.printf("[BLE] resume failed/unacknowledged: %s\n", resp.isEmpty() ? "no reply" : resp.c_str());
        return _resumeGuard.reply();
    }
    return wb_resume_guard::Guard::acceptedReply();
}

String WallboxBLE::_sendChargeGuarded(const char* par, uint32_t timeoutMs, bool deferred) {
    const auto kind = wb_stop_guard::kindOf(bapi::MET_START_STOP, par);
    if (kind == wb_stop_guard::Kind::Start) {
        if (_positiveInvalid()) return _chargeCancelled() ? cancelledReply() : expiredReply();
        const auto action = _resumeGuard.startAction(schedulePaused());
        if (action == wb_resume_guard::Guard::StartAction::Block) {
            Log.printf("[BLE] w_cha start blocked: resume %s\n", _resumeGuard.name());
            return _resumeGuard.reply();
        }
        if (action == wb_resume_guard::Guard::StartAction::Resume)
            return _resumeCharging(timeoutMs);
    } else {
        _chargeWriteCommitted = false;
        const auto state = _resumeGuard.state();
        if (state == wb_resume_guard::Guard::State::Stopping ||
            state == wb_resume_guard::Guard::State::StopFailed ||
            state == wb_resume_guard::Guard::State::RecoveryRequired)
            return _resumeGuard.reply();
        if (state == wb_resume_guard::Guard::State::StopUnsent)
            _stopAwaitingReconnect = false;
        _resumeGuard.requestStop(millis());
    }
    const bool recent = _recentlySent(kind);
    const bool legacy = _isZentri && _chgProject.length() == 0;
    if (kind == wb_stop_guard::Kind::Stop && deferred && legacy) {
        _resumeGuard.stopUnconfirmed(millis());
        return "{\"error\":{\"code\":-1,\"message\":\"deferred stop unconfirmed: legacy status cannot guard toggle\"}}";
    }
    if (kind == wb_stop_guard::Kind::Stop && legacy && _resumeGuard.stopPending()) {
        _resumeGuard.stopUnconfirmed(millis());
        return "{\"error\":{\"code\":-1,\"message\":\"stop unconfirmed: legacy start outcome cannot guard toggle\"}}";
    }
    String fresh;
    if ((!recent || kind == wb_stop_guard::Kind::Stop) && !legacy)
        fresh = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 3000);
    if (kind == wb_stop_guard::Kind::Stop && !_chargeTransportConnected()) {
        _retainUnsentStop();
        return _resumeGuard.reply();
    }
    if (kind == wb_stop_guard::Kind::Stop && !legacy &&
        wb_stop_guard::decide(kind, false, fresh, false) == wb_stop_guard::Verdict::Unreadable) {
        _retainUnsentStop();
        return _resumeGuard.reply();
    }
    const auto verdict = wb_stop_guard::decide(kind, recent, fresh, legacy);
    if (verdict == wb_stop_guard::Verdict::Send) {
        if (kind == wb_stop_guard::Kind::Start && _positiveInvalid())
            return _chargeCancelled() ? cancelledReply() : expiredReply();
        if (kind == wb_stop_guard::Kind::Start) _resumeGuard.begin(millis());
        String resp = _sendCommandDirect(bapi::MET_START_STOP, par, timeoutMs);
        if (kind == wb_stop_guard::Kind::Stop) {
            if (!_chargeWriteCommitted) {
                _retainUnsentStop();
                return _resumeGuard.reply();
            }
            _lastStopSentMs = millis();
            _lastStopSentValid = true;
            _lastStartSentValid = false;
            _resumeGuard.stopped(resp, millis());
            return _resumeGuard.reply();
        } else {
            if (!_chargeWriteCommitted) {
                _resumeGuard.cancelBeforeSend();
                return _chargeCancelled() ? cancelledReply() : expiredReply();
            }
            _lastStartSentMs = millis();
            _lastStartSentValid = true;
            _lastStopSentValid = false;
            _resumeGuard.complete(resp);
        }
        return resp;
    }
    Log.printf("[BLE] w_cha %s %s: %s\n", par,
               verdict == wb_stop_guard::Verdict::Skip ? "skipped" : "not sent",
               wb_stop_guard::reason(kind, recent, verdict));
    if (verdict == wb_stop_guard::Verdict::Unreadable) {
        if (kind == wb_stop_guard::Kind::Stop) _resumeGuard.stopUnconfirmed(millis());
        return wb_stop_guard::unreadableReply();
    }
    if (kind == wb_stop_guard::Kind::Stop && recent && !_resumeGuard.stopPending())
        return "{\"error\":{\"code\":-1,\"message\":\"stop unconfirmed; recent toggle not retried\"}}";
    if (kind == wb_stop_guard::Kind::Stop && !_resumeGuard.stopPending() && !legacy &&
        !wb_resume_guard::isSettled(fresh)) {
        _resumeGuard.stopUnconfirmed(millis());
        return _resumeGuard.reply();
    }
    return _resumeGuard.stopPending() ? _resumeGuard.reply() : wb_stop_guard::skippedReply(kind);
}

String WallboxBLE::_reconcileResume() {
    const bool legacy = _isZentri && _chgProject.length() == 0;
    if (legacy)
        return "{\"error\":{\"code\":-1,\"message\":\"reconciliation unsupported on legacy status protocol\"}}";
    const String fresh = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 3000);
    if (_chargeCancelled() || !_resumeGuard.reconcile(fresh, millis())) {
        Log.println("[BLE] reconciliation rejected: interlock/state not eligible or superseded");
        return "{\"error\":{\"code\":-1,\"message\":\"reconciliation requires failed/unresolved interlock and fresh zero-power paused/unplugged state\"}}";
    }
    // Ensure the second sample comes from a later poll, not the pre-command
    // cached reading. No timeout or single observation releases the latch.
    _lastStatusPoll = millis();
    _recoveryGeneration = _executingGeneration;
    Log.println("[BLE] operator reconciliation armed; awaiting independent settled status");
    return _resumeGuard.reply();
}

// Extract r_dat.st (charger status enum) from a status JSON, or -1 if absent.
static int statusStOf(const String& js) {
    if (js.isEmpty()) return -1;
    JsonDocument d;
    if (deserializeJson(d, js) != DeserializationError::Ok) return -1;
    JsonVariantConst st = d["r"]["st"];
    return st.is<int>() ? st.as<int>() : -1;
}

// The read half of the periodic status poll (_pollStatus caches the result and
// feeds it to the resume guard).
WallboxBLE::PolledStatus WallboxBLE::_readPolledStatus() {
    String resp = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 5000);
    if (resp.isEmpty() && isConnected()) {
        // One retry — on a marginal BLE link (e.g. an antenna-less S3 through a
        // charger enclosure, #20) the periodic r_dat can drop while an occasional
        // read still gets through, leaving the status cache empty for the whole
        // session. Cheap insurance; on a healthy link the first read succeeds.
        delay(50);
        resp = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 5000);
    }
    PolledStatus poll;
    poll.observation = resp;
    // Receipt time of `observation`: later work in this poll (a deferred STOP)
    // must not make the sample look newer.
    poll.observedAt = _chargeNowMs();
    bool storeStatus = !resp.isEmpty();
    if (storeStatus) {
        // Charging-blip debounce (ollitaipale #47). Plus chargers occasionally
        // return a single transient "Waiting for Car"/"Paused" status mid-charge
        // (a pilot/CP blip or the car's negotiation dropping for a moment). Since
        // the status poll is every 10 s, that one anomalous read flapped the
        // charging switch / status entity off for a full 10 s. When the status
        // flips Charging -> not-charging, re-read ONCE immediately: if the
        // confirm says Charging, the blip was transient -> keep the last-good
        // charging status (skip this store). A failed/empty confirm also keeps
        // last-good (never treat a dropped read as a stop). A confirmed
        // not-charging is real -> store the fresh confirm. User-issued stops go
        // through the command path, not this poll, so they are unaffected.
        const int newSt  = statusStOf(resp);
        const int prevSt = statusStOf(_cachedStatusJson);
        if (prevSt == 1 && newSt != -1 && newSt != 1 && isConnected()) {
            delay(50);
            String confirm = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 5000);
            poll.observation = confirm;
            poll.observedAt = _chargeNowMs();
            const int confSt = statusStOf(confirm);
            if (confSt == 1 || confirm.isEmpty()) {
                storeStatus = false;   // transient blip / dropped confirm — hold last-good
                Log.printf("[BLE] status blip suppressed (st %d->%d, confirm=%d) — kept Charging\n",
                           prevSt, newSt, confSt);
            } else {
                resp = confirm;        // confirmed real transition — use freshest read
            }
        }
    }
    // A failed or suppressed poll is an unreadable observation: it resets
    // settled evidence and revokes a reconciliation, but releases nothing and
    // keeps a STOP intent.
    if (storeStatus) poll.status = resp;
    else _observeResume("");
    return poll;
}

void WallboxBLE::_observeResume(const String& status) {
    // Order evidence/recovery completion against STOP admission. Never hold
    // admission while applying the resulting BLE action.
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    if (_resumeGuard.state() == wb_resume_guard::Guard::State::Reconciling &&
        _recoveryGeneration != _chargeGeneration.load())
        _resumeGuard.revokeReconciliation();
    const bool stop = _resumeGuard.observe(status, _isZentri && _chgProject.length() == 0);
    xSemaphoreGive(_reqAdmissionMutex);
    if (stop) {
        Log.println("[BLE] resumed session detected; applying pending stop through fresh-state guard");
        _sendChargeGuarded(isPlusCommandFamily() ? "0" : "2", 5000);
    }
    _reportResumeState();
}

void WallboxBLE::_observeResumePolicy(const String& fresh) {
    _reportResumeState(_resumeGuard.observePolicy(fresh));
}

void WallboxBLE::_reportResumeState(bool force) {
    const auto state = _resumeGuard.state();
    if (!force && state == _reportedResumeState) return;
    _reportedResumeState = state;
    Log.printf("[BLE] charging resume: %s\n", _resumeGuard.name());
    if (_mqttPubEnabled)
        _enqueueMqttPub("charging", std::make_shared<String>(_resumeGuard.reply()));
}
