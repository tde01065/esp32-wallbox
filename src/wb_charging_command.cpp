#include "wb_charging_command.h"
#include "wb_ble.h"
#include "wb_cmd.h"
#include "wb_command_result.h"
#include "wb_log.h"

#include <cstring>

namespace wb_charging_command {

bool handles(const String& subtopic) {
    return subtopic == "charging" || subtopic == "resume_schedule" ||
        subtopic == "recover_resume";
}

bool handle(const String& subtopic, const char* payload,
            const std::function<void(const String&)>& publish) {
    String sub = subtopic;
    // cmd/charging also accepts {"action":...,"id":...}; plain payloads are
    // unchanged and produce no correlated result.
    wb_command_result::Request typed;
    if (sub == "charging" && wb_command_result::parseCharging(payload, typed)) {
        if (typed.error) {
            Log.printf("[CMD] charging request rejected: %s\n", typed.error);
            publish(wallboxBLE.commandResultJson(typed.id, "rejected", typed.error));
            return false;
        }
        payload = typed.action;
        if (strcmp(typed.action, "resume") == 0) sub = "resume_schedule";
    }
    const char* commandId = typed.id[0] ? typed.id : nullptr;
    String action = payload;
    action.toLowerCase();
    const bool stop = sub == "charging" &&
        (action == "stop" || action == "pause" || action == "2");
    if (!wallboxBLE.isConnected() && !stop) {
        Log.println("[MQTT] BLE not connected, ignoring command");
        publish(commandId
            ? wallboxBLE.commandResultJson(commandId, "rejected", "ble_disconnected")
            : String("{\"error\":\"ble_disconnected\",\"retry\":true}"));
        return false;
    }
    String value;
    if (sub == "recover_resume") {
        value = action;
        action = "recover_resume";
    } else if (sub == "resume_schedule") {
        action = "resume";
    } else if (action == "start" || action == "1") {
        action = "start";
    } else if (stop) {
        action = "stop";
    } else {
        Log.printf("[CMD] Unknown charging action: %s\n", payload);
        return false;
    }
    const wb_cmd::Plan plan = wb_cmd::buildCommand(action, value, "", "", "");
    if (plan.outcome == wb_cmd::Plan::RESPOND) {
        Log.printf("[CMD] MQTT %s: %s\n", action.c_str(), plan.responseJson.c_str());
        publish(commandId
            ? wallboxBLE.commandResultJson(commandId, "not_dispatched",
                  wb_command_result::skipReason(plan.responseJson))
            : plan.responseJson);
        return false;
    }
    const uint32_t reqId = wallboxBLE.enqueueRequest(
        plan.met.c_str(), plan.par.c_str(), WallboxBLE::ReplyMode::MQTT_PUBLISH,
        nullptr, 0, commandId);
    if (reqId == 0) {
        Log.printf("[CMD] MQTT %s not accepted: BLE queue unavailable/full\n", action.c_str());
        publish(commandId
            ? wallboxBLE.commandResultJson(commandId, "rejected", "busy")
            : String("{\"error\":\"busy\",\"retry\":true}"));
        return false;
    }
    Log.printf("[CMD] MQTT %s accepted by queue (reqId=%u); charger outcome pending\n",
               action.c_str(), (unsigned)reqId);
    if (commandId)
        publish(wallboxBLE.commandResultJson(commandId, "accepted", nullptr));
    else if (stop)
        publish("{\"status\":\"pending\",\"stop\":\"unconfirmed\"}");
    return true;
}

}  // namespace wb_charging_command
