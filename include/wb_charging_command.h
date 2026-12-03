#pragma once

#include <Arduino.h>
#include <functional>

// MQTT routing of the charging command topics: cmd/charging, cmd/resume_schedule
// and cmd/recover_resume. Contract: docs/session-observation.md.
namespace wb_charging_command {

bool handles(const String& subtopic);

// publish sends a body on <base>/response/charging. Returns true when a request
// was queued, so the caller can ask for an early repoll.
bool handle(const String& subtopic, const char* payload,
            const std::function<void(const String&)>& publish);

}  // namespace wb_charging_command
