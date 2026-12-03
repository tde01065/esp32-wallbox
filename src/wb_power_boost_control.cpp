// Typed Power Boost requests, executed on the BLE task from the existing
// request queue (method wb_power_boost::kQueueMethod). Each request is one
// bounded sequence: fresh r_hsh read, at most one w_hsh write that keeps the
// configured limit and flips only the sign, then a fresh r_hsh readback.
// No retries. See docs/CHARGER_QUIRKS.md §7.
//
// STOP priority: a STOP admitted during the sequence cannot interrupt the BAPI
// call already in flight (_sendCommandDirect waits up to kBapiTimeoutMs for
// its reply; the BLE task is the only caller, so its mutex is uncontended).
// The pending STOP is checked before each later call and the sequence ends
// there, so the STOP waits for at most ONE Power Boost BAPI call.
#include "wb_ble.h"
#include "wb_log.h"

#include <cstdio>

using wb_power_boost::Outcome;
using wb_power_boost::Request;
using wb_power_boost::Result;
using wb_power_boost::Sample;

wb_power_boost::Sample WallboxBLE::powerBoost() {
    Sample cached;
    if (!_cacheMutex || xSemaphoreTake(_cacheMutex, portMAX_DELAY) != pdTRUE) return cached;
    cached = _powerBoostSample;
    xSemaphoreGive(_cacheMutex);
    return wb_power_boost::current(cached, isConnected(), _bleLinkSerial.load());
}

void WallboxBLE::_storePowerBoost(const wb_power_boost::Sample& sample) {
    if (!_cacheMutex || xSemaphoreTake(_cacheMutex, portMAX_DELAY) != pdTRUE) return;
    _powerBoostSample = sample;
    xSemaphoreGive(_cacheMutex);
}

wb_power_boost::Sample WallboxBLE::_readPowerBoost() {
    const uint32_t link = _bleLinkSerial.load();
    const String reply = _sendCommandDirect(bapi::MET_GET_POWER_BOOST, "null",
                                            wb_power_boost::kBapiTimeoutMs);
    Sample sample = wb_power_boost::parseRead(reply, _chargeNowMs(), link);
    if (sample.known() && (!isConnected() || _bleLinkSerial.load() != link)) {
        sample = Sample();
        sample.error = "link_lost";
    }
    _storePowerBoost(sample);
    if (sample.known())
        Log.printf("[BLE] Power Boost: %s, limit %d A\n",
                   sample.activation == wb_power_boost::Activation::Enabled ? "enabled" : "disabled",
                   sample.limitA);
    else
        Log.printf("[BLE] Power Boost: unknown (%s)\n", sample.error);
    return sample;
}

String WallboxBLE::_executePowerBoostRequest(const BleReq& req) {
    Request request;
    if (!wb_power_boost::parseRequest(req.par, request))
        return wb_power_boost::rejectionJson(nullptr, "invalid_payload");

    if (_priorityStopPending.load())   // admitted after this request was claimed
        return wb_power_boost::resultJson(request, {Outcome::Preempted, "stop_pending"}, 0,
                                          Sample(), _chargeNowMs());
    const Sample before = _readPowerBoost();
    if (!before.known())
        return wb_power_boost::resultJson(request, {Outcome::ReadFailed, before.error}, 0,
                                          before, _chargeNowMs());
    if (request == Request::Read)
        return wb_power_boost::resultJson(request, {Outcome::Observed, nullptr}, 0,
                                          before, _chargeNowMs());
    const int value = wb_power_boost::writeValue(request, before);
    if (value == 0)
        return wb_power_boost::resultJson(request, {Outcome::Unchanged, nullptr}, 0,
                                          before, _chargeNowMs());
    // A STOP admitted during the read goes next; no write behind it.
    if (_priorityStopPending.load())
        return wb_power_boost::resultJson(request, {Outcome::Preempted, "stop_pending"}, 0,
                                          before, _chargeNowMs());
    if (!isConnected() || _bleLinkSerial.load() != before.link)
        return wb_power_boost::resultJson(request, {Outcome::Preempted, "link_lost"}, 0,
                                          Sample(), _chargeNowMs());

    // From here the earlier read is no longer evidence of the configuration.
    Sample pending;
    pending.error = "write_in_progress";
    _storePowerBoost(pending);
    char par[12];
    snprintf(par, sizeof(par), "%d", value);
    const uint64_t sentAt = _chargeNowMs();
    const String reply = _sendCommandDirect(bapi::MET_SET_POWER_BOOST, par,
                                            wb_power_boost::kBapiTimeoutMs);
    const bool ack = wb_power_boost::writeAcknowledged(reply);

    Sample after;
    if (_priorityStopPending.load()) {
        after.error = "stop_pending";   // leave unknown; the STOP runs next
        _storePowerBoost(after);
    } else {
        after = _readPowerBoost();
    }
    const Result result = wb_power_boost::verify(value, ack, after, sentAt, before.link);
    Log.printf("[BLE] Power Boost %s: wrote %s, ack=%d, result=%d\n",
               wb_power_boost::requestName(request), par, ack ? 1 : 0, (int)result.outcome);
    return wb_power_boost::resultJson(request, result, value, after, _chargeNowMs());
}

String WallboxBLE::powerBoostStatusFields() {
    return wb_power_boost::gatewayFields(powerBoost(), _chargeNowMs());
}
