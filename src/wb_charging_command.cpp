#include "wb_charging_command.h"
#include "wb_ble.h"
#include "wb_cmd.h"
#include "wb_log.h"

namespace wb_charging_command {

bool handles(const String& subtopic) {
    return subtopic == "charging" || subtopic == "resume_schedule";
}

bool handle(const String& subtopic, const char* payload,
            const std::function<void(const String&)>& publish) {
    String action = payload;
    action.toLowerCase();
    const bool stop = subtopic == "charging" &&
        (action == "stop" || action == "pause" || action == "2");
    if (subtopic == "resume_schedule") {
        action = "resume";
    } else if (action == "start" || action == "1") {
        action = "start";
    } else if (stop) {
        action = "stop";
    } else {
        Log.printf("[CMD] Unknown charging action: %s\n", payload);
        return false;
    }
    if (!wallboxBLE.chargeManaged() && !wallboxBLE.isConnected() && !stop) {
        Log.println("[MQTT] BLE not connected, ignoring command");
        publish("{\"error\":\"ble_disconnected\",\"retry\":true}");
        return false;
    }
    // Managed (cmd/desired): buildCommand refuses with {"error":"managed"}.
    const wb_cmd::Plan plan = wb_cmd::buildCommand(action, "", "", "", "");
    if (plan.outcome == wb_cmd::Plan::RESPOND) {
        Log.printf("[CMD] MQTT %s: %s\n", action.c_str(), plan.responseJson.c_str());
        publish(plan.responseJson);
        return false;
    }
    const uint32_t reqId = wallboxBLE.enqueueRequest(
        plan.met.c_str(), plan.par.c_str(), WallboxBLE::ReplyMode::MQTT_PUBLISH, nullptr, 0);
    if (reqId == 0) {
        Log.printf("[CMD] MQTT %s not accepted: BLE queue unavailable/full\n", action.c_str());
        publish("{\"error\":\"busy\",\"retry\":true}");
        return false;
    }
    Log.printf("[CMD] MQTT %s accepted by queue (reqId=%u); charger outcome pending\n",
               action.c_str(), (unsigned)reqId);
    if (stop) publish("{\"status\":\"pending\",\"stop\":\"unconfirmed\"}");
    return true;
}

}  // namespace wb_charging_command
