#pragma once

#include <Arduino.h>
#include <functional>

// MQTT routing of the legacy one-shot charging topics cmd/charging and
// cmd/resume_schedule. Refused while charging is managed by cmd/desired
// (docs/desired-state-contract.md).
namespace wb_charging_command {

bool handles(const String& subtopic);

// publish sends a body on <base>/response/charging. Returns true when a request
// was queued, so the caller can ask for an early repoll.
bool handle(const String& subtopic, const char* payload,
            const std::function<void(const String&)>& publish);

}  // namespace wb_charging_command
