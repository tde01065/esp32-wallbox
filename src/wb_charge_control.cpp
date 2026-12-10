// Charge control: queue admission, the unmanaged one-shot w_cha path and the
// desired-state executor glue (pure logic in wb_desired / wb_stop_guard).
#include "wb_ble.h"
#include "wb_log.h"
#include "wb_stop_guard.h"

#include <ArduinoJson.h>
#include <cstdlib>
#include <cstring>

static int statusStOf(const String& js);

uint32_t WallboxBLE::enqueueRequest(const char* met, const char* par,
                                    ReplyMode replyMode, TaskHandle_t waiter,
                                    uint32_t bapiTimeoutMs) {
    if (!_reqQueue || !met || !_reqAdmissionMutex) {
        Log.println("[BLE] enqueueRequest: queue/admission not initialized");
        return 0;
    }
    BleReq req = {};
    do {
        req.reqId = __atomic_fetch_add(&_nextReqId, 1, __ATOMIC_RELAXED);
    } while (req.reqId == 0);
    strncpy(req.met, met, sizeof(req.met) - 1);
    if (par) strncpy(req.par, par, sizeof(req.par) - 1);
    req.replyMode = replyMode;
    req.waiter = waiter;
    req.bapiTimeoutMs = bapiTimeoutMs;
    if (xQueueSend(_reqQueue, &req, 0) != pdTRUE) {
        Log.printf("[BLE] enqueueRequest %s: queue full, dropped\n", met);
        return 0;
    }
    return req.reqId;
}

bool WallboxBLE::isChargeMethod(const char* met) {
    return met && (strcmp(met, bapi::MET_START_STOP) == 0 || strcmp(met, bapi::MET_LOCK) == 0 ||
                   strcmp(met, bapi::MET_SET_CURRENT) == 0 || strcmp(met, "s_cmode") == 0);
}

bool WallboxBLE::_recentlySent(wb_stop_guard::Kind kind) const {
    const bool stop = kind == wb_stop_guard::Kind::Stop;
    const bool valid = stop ? _lastStopSentValid : _lastStartSentValid;
    const uint32_t last = stop ? _lastStopSentMs : _lastStartSentMs;
    return valid && (millis() - last) <
        (stop ? wb_stop_guard::kRecentMs : wb_stop_guard::kRecentStartMs);
}

// The dispatch commitment, right before a charge method goes on the wire.
// A deny (or a managed flip) between decision and write cancels a positive
// write here: it is then reported not_sent, never transmitted.
bool WallboxBLE::_commitChargeDispatch(const char* met, const char* par, bool transportConnected) {
    if (!isChargeMethod(met)) return true;
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    bool commit = transportConnected && isConnected();
    if (commit) {
        const wb_desired::Permission perm = wb_desired::permission(_desired, _chargeNowMs());
        switch (_chargeOrigin) {
        case ChargeOrigin::Legacy:
            commit = !_desired.managed;
            break;
        case ChargeOrigin::ExecutorPositive:
            // Current: the latest limit. UNLOCK/START/resume: the latest limit
            // still equals the configured current the decision observed.
            commit = perm.allowed && perm.currentA ==
                (strcmp(met, bapi::MET_SET_CURRENT) == 0 ? atoi(par ? par : "") : _positiveCurrentA);
            break;
        case ChargeOrigin::ExecutorNegative:
            break;
        }
    }
    if (commit) _chargeWriteCommitted = true;
    xSemaphoreGive(_reqAdmissionMutex);
    return commit;
}

static void settleAfterStop(bool stopValid, uint32_t stopAtMs) {
    if (!stopValid) return;
    const uint32_t since = millis() - stopAtMs;
    if (since < wb_stop_guard::kSettleBeforeCmodeMs)
        vTaskDelay(pdMS_TO_TICKS(wb_stop_guard::kSettleBeforeCmodeMs - since));
}

// Unmanaged one-shot w_cha (cmd/charging, HTTP start/stop): written only when a
// fresh r_dat makes the toggle safe (wb_stop_guard).
String WallboxBLE::_sendChargeGuarded(const char* par, uint32_t timeoutMs) {
    const auto kind = wb_stop_guard::kindOf(bapi::MET_START_STOP, par);
    const bool recent = _recentlySent(kind);
    const bool legacy = _isZentri && _chgProject.length() == 0;
    String fresh;
    if ((!recent || kind == wb_stop_guard::Kind::Stop) && !legacy)
        fresh = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 3000);
    const auto verdict = wb_stop_guard::decide(kind, recent, fresh, legacy);
    if (verdict != wb_stop_guard::Verdict::Send) {
        Log.printf("[BLE] w_cha %s %s: %s\n", par,
                   verdict == wb_stop_guard::Verdict::Skip ? "skipped" : "not sent",
                   wb_stop_guard::reason(kind, recent, verdict));
        return verdict == wb_stop_guard::Verdict::Unreadable
            ? String(wb_stop_guard::unreadableReply()) : String(wb_stop_guard::skippedReply(kind));
    }
    _chargeOrigin = ChargeOrigin::Legacy;
    _chargeWriteCommitted = false;
    const String resp = _sendCommandDirect(bapi::MET_START_STOP, par, timeoutMs);
    if (_chargeWriteCommitted) {
        const bool stop = kind == wb_stop_guard::Kind::Stop;
        (stop ? _lastStopSentMs : _lastStartSentMs) = millis();
        _lastStopSentValid = stop;
        _lastStartSentValid = !stop;
    }
    return resp;
}

// ---- Desired state ----

// Called once at boot, before begin() and before MQTT can deliver cmd/desired.
void WallboxBLE::setDesiredManaged(bool managed) {
    if (!_reqAdmissionMutex) _reqAdmissionMutex = xSemaphoreCreateMutex();
    _desired = wb_desired::boot(managed, esp_random());
    _managedMirror = managed;
    _desiredWake = true;
}

wb_desired::Outcome WallboxBLE::applyDesired(const wb_desired::Message& msg) {
    const uint32_t random = esp_random();
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    const wb_desired::Outcome outcome = wb_desired::accept(_desired, msg, _chargeNowMs(), random);
    const bool managed = _desired.managed;
    xSemaphoreGive(_reqAdmissionMutex);
    _managedMirror = managed;
    if (outcome.result == wb_desired::Result::Accepted) _desiredWake = true;
    return outcome;
}

bool WallboxBLE::chargeManaged() { return _managedMirror.load(); }

// Loop tick: a lease expiry ends the adoption (new epoch) and changes the
// effective permission without a message; run the executor right away.
void WallboxBLE::_desiredTick() {
    if (!_reqAdmissionMutex) return;
    const uint32_t random = esp_random();
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    const uint64_t now = _chargeNowMs();
    if (wb_desired::expireLease(_desired, now, random))
        Log.println("[DESIRED] lease expired: adoption ended");
    const bool allowed = wb_desired::permission(_desired, now).allowed;
    xSemaphoreGive(_reqAdmissionMutex);
    if (allowed != _desiredAllowedSeen) _desiredWake = true;
}

// Runs on the BLE task after each r_dat poll: one action per cycle.
void WallboxBLE::_runDesiredExecutor() {
    if (!_cacheMutex || !_reqAdmissionMutex) return;
    xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
    const wb_desired::State desired = _desired;
    xSemaphoreGive(_reqAdmissionMutex);
    const uint64_t now = _chargeNowMs();
    const wb_desired::Permission perm = wb_desired::permission(desired, now);
    _desiredAllowedSeen = perm.allowed;

    wb_desired::Observation obs;
    obs.bleConnected = _chargeTransportConnected();
    obs.overridePaused = desired.managed && perm.allowed && schedulePaused();
    xSemaphoreTake(_cacheMutex, portMAX_DELAY);
    const auto snap = _sessionObservation.snapshot();
    xSemaphoreGive(_cacheMutex);
    obs.hasStatus = snap.hasStatus;
    obs.statusAtMs = snap.statusUptimeMs;
    obs.status = snap.status;
    obs.started = snap.statusStarted;
    obs.hasCurrent = snap.hasConfiguredCurrent;
    obs.currentA = snap.configuredCurrentA;
    obs.lock = snap.lock == wb_session_observation::Lock::Locked ? 1
        : snap.lock == wb_session_observation::Lock::Unlocked ? 0 : -1;

    wb_desired::observe(_execMemory, obs);
    wb_desired::Decision decision =
        wb_desired::decide(desired.managed, perm, obs, _execMemory, now);
    _positiveCurrentA = obs.currentA;
    auto result = wb_desired::ActionResult::None;
    if (decision.action != wb_desired::Action::None) {
        bool committed = false;
        const String reply = _executeDesired(decision.action, perm.currentA, committed);
        result = wb_desired::classifyReply(reply, committed);
        if (committed)
            wb_desired::recordWrite(_execMemory, decision.action, perm.currentA, _chargeNowMs());
        Log.printf("[DESIRED] %s %d -> %s (execution %s)\n",
                   wb_desired::actionName(decision.action),
                   decision.action == wb_desired::Action::SetCurrent ? perm.currentA : -1,
                   wb_desired::actionResultName(result),
                   wb_desired::executionName(decision.execution));
        // Non-toggle writes are followed by the next step straight away.
        if (committed && result == wb_desired::ActionResult::Acknowledged &&
            (decision.action == wb_desired::Action::SetCurrent ||
             decision.action == wb_desired::Action::Lock ||
             decision.action == wb_desired::Action::Unlock))
            _desiredWake = true;
    }
    // Verified release: nothing left to do under deny (fresh, locked, not
    // started or queued, no toggle outcome pending). Unless a newer message
    // arrived meanwhile, hand the charger back.
    if (desired.releasing && decision.action == wb_desired::Action::None &&
        decision.execution == wb_desired::Execution::Idle) {
        const uint32_t random = esp_random();
        xSemaphoreTake(_reqAdmissionMutex, portMAX_DELAY);
        const bool unchanged = _desired.releasing && _desired.seq == desired.seq &&
            strcmp(_desired.controller, desired.controller) == 0;
        if (unchanged) wb_desired::completeRelease(_desired, random);
        xSemaphoreGive(_reqAdmissionMutex);
        if (unchanged) {
            _managedMirror = false;
            decision.execution = wb_desired::Execution::Unmanaged;
            Log.println("[DESIRED] release verified: unmanaged");
        }
    }
    xSemaphoreTake(_cacheMutex, portMAX_DELAY);
    _execution = decision.execution;
    if (decision.action != wb_desired::Action::None) {
        _lastAction = decision.action;
        _lastActionResult = result;
        _lastActionAt = _chargeNowMs();
    }
    xSemaphoreGive(_cacheMutex);
}

// Perform one executor action. An empty reply with committed == false means
// not_sent (disqualified by a fresh pre-read or cancelled at the commitment).
String WallboxBLE::_executeDesired(wb_desired::Action action, int currentA, bool& committed) {
    using wb_desired::Action;
    const bool positive = action == Action::SetCurrent || action == Action::Unlock ||
        action == Action::Start || action == Action::Resume;
    String reply;
    _chargeWriteCommitted = false;
    if (action == Action::Stop || action == Action::Start || action == Action::Resume) {
        // Toggles only on a freshly observed state (verified w_cha semantics).
        const String fresh = _sendCommandDirect(bapi::MET_GET_STATUS, "null", 3000);
        if (!fresh.isEmpty()) _observeSessionStatus(fresh, _chargeNowMs());
        const auto kind = action == Action::Stop ? wb_stop_guard::Kind::Stop : wb_stop_guard::Kind::Start;
        bool ok = wb_stop_guard::decide(kind, false, fresh, false) == wb_stop_guard::Verdict::Send &&
            (action == Action::Stop || statusStOf(fresh) == 4);
        if (ok && action != Action::Stop) {
            // START/resume: the newest sample must itself confirm the configured
            // current; the dispatch commitment then checks it against the latest limit.
            xSemaphoreTake(_cacheMutex, portMAX_DELAY);
            const auto snap = _sessionObservation.snapshot();
            xSemaphoreGive(_cacheMutex);
            _positiveCurrentA = snap.hasStatus && snap.hasConfiguredCurrent ? snap.configuredCurrentA : -1;
            ok = _positiveCurrentA == currentA;
        }
        if (!ok) {
            Log.printf("[DESIRED] %s not sent: fresh status %d, current %d\n",
                       wb_desired::actionName(action), statusStOf(fresh), _positiveCurrentA);
            committed = false;
            return String();
        }
    }
    if (action == Action::Resume) settleAfterStop(_lastStopSentValid, _lastStopSentMs);
    _chargeOrigin = positive ? ChargeOrigin::ExecutorPositive : ChargeOrigin::ExecutorNegative;
    _chargeWriteCommitted = false;
    switch (action) {
    case Action::SetCurrent:
        reply = _sendCommandDirect(bapi::MET_SET_CURRENT, String(currentA).c_str(), 5000);
        break;
    case Action::Lock:
    case Action::Unlock:
        reply = _sendCommandDirect(bapi::MET_LOCK, action == Action::Lock ? "1" : "0", 5000);
        break;
    case Action::Stop:
        reply = _sendCommandDirect(bapi::MET_START_STOP, isPlusCommandFamily() ? "0" : "2", 5000);
        break;
    case Action::Start:
        reply = _sendCommandDirect(bapi::MET_START_STOP, "1", 5000);
        break;
    case Action::Resume:
        reply = _sendCommandDirect("s_cmode", "{\"mode\":0}", 5000);
        break;
    case Action::None:
        break;
    }
    _chargeOrigin = ChargeOrigin::Legacy;
    committed = _chargeWriteCommitted;
    if (committed && (action == Action::Stop || action == Action::Start || action == Action::Resume)) {
        const bool stop = action == Action::Stop;
        (stop ? _lastStopSentMs : _lastStartSentMs) = millis();
        _lastStopSentValid = stop;
        _lastStartSentValid = !stop;
    }
    // Lock observation must be fresh before the next decision.
    if (committed && (action == Action::Lock || action == Action::Unlock)) _pollRealtime();
    return reply;
}

// Extract r_dat.st (charger status enum) from a status JSON, or -1 if absent.
static int statusStOf(const String& js) {
    if (js.isEmpty()) return -1;
    JsonDocument d;
    if (deserializeJson(d, js) != DeserializationError::Ok) return -1;
    JsonVariantConst st = d["r"]["st"];
    return st.is<int>() ? st.as<int>() : -1;
}

// The read half of the periodic status poll (_pollStatus caches the result).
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
    // Receipt time of `observation`: later work in this poll must not make the
    // sample look newer.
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
    if (storeStatus) poll.status = resp;
    return poll;
}
