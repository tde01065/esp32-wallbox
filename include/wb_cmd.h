#pragma once
#include <Arduino.h>

// Shared /api/command action resolver (#179). The sync (wb_web.cpp) and async
// (wb_web_async.cpp) handlers used to carry byte-identical copies of the
// action -> BAPI met/par mapping, the idempotent start/stop skip, the
// control-owner tagging, the model-aware stop parameter, the resume defensive-
// Stop, and the current clamp. They drifted repeatedly (the Pulsar-Plus stop
// par and the 40 A current ceiling were each fixed in one copy but not the
// other across several releases). This module holds the ONE copy; each handler
// only does its own transport-specific param extraction and response sending.
namespace wb_cmd {

struct Plan {
    // ENQUEUE -> caller enqueues {met, par} on the BLE queue.
    // RESPOND -> caller sends `responseJson` with `statusCode` and returns
    //            (idempotent skip = 200, bad request = 400, managed = 409).
    enum Outcome { ENQUEUE, RESPOND };
    Outcome outcome = ENQUEUE;
    String  met;
    String  par;
    String  responseJson;
    int     statusCode = 200;
};

// Resolve a command. `value` is used only by action=="current"; `metParam` /
// `parParam` only by action=="bapi". May perform transport-agnostic side
// effects on the global charger: wb_control::recordCommand(owner) for
// charge-affecting actions. A paused start resolves to s_cmode only. While
// charging is managed (cmd/desired), charge-affecting actions and raw BAPI
// writes of w_cha/w_lck/w_mxI/s_cmode respond 409 {"error":"managed"}.
// enqueueRequest() copies met/par, so the Plan need only outlive that call.
Plan buildCommand(const String& action, const String& value,
                  const String& owner, const String& metParam,
                  const String& parParam);

}  // namespace wb_cmd
