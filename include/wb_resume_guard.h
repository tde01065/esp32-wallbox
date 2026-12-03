#pragma once

#include <Arduino.h>
#include <atomic>

namespace wb_resume_guard {

bool isResumeCommand(const char* met, const char* par);
bool commandAccepted(const String& reply);
bool isSettled(const String& status);

// State transitions belong to the BLE task. Admission may atomically latch
// delayed-start recovery under the shared dispatch/admission lock.
class Guard {
public:
    enum class State {
        Idle, Pending, Unresolved, Failed, Charging,
        StopPending, StopUnresolved, StopUnsent, Stopping, StopFailed, Reconciling, PolicyWaiting,
        RecoveryRequired
    };
    enum class StartAction { Start, Resume, Block };
    static const uint32_t kUnresolvedMs = 120000;

    State state() const { return _state.load(); }
    bool blocksStart() const;
    StartAction startAction(bool overrideActive) const;
    bool begin(uint32_t now, bool policyResume = false);
    void cancelBeforeSend();
    bool complete(const String& reply);
    void positiveCommitted() { _earlierStartUnresolved = true; }
    void stopAdmitted();
    bool recoveryRequired() const { return _delayedStartRecovery.load(); }
    void requestStop(uint32_t now);
    bool stopPending() const;
    void stopped(const String& reply, uint32_t now);
    void stopUnsent(uint32_t now);
    void stopUnconfirmed(uint32_t now);
    // Explicit operator reconciliation, never an automatic timeout fallback.
    bool reconcile(const String& fresh, uint32_t now);
    void revokeReconciliation();
    // BLE loss: settled samples from before the gap are not consecutive with
    // later ones. State, verification, STOP intent and latches are kept.
    void discardSettledEvidence() { _settledSamples = 0; }
    // Returns true only when a deferred stop can be considered by the normal
    // fresh-state stop guard. st 2 is started, but is NOT confirmed charging.
    bool observe(const String& status, bool legacy = false);
    // Only fresh post-command r_lse reads, once per periodic poll; never cache.
    // Returns true when a diagnostic changes, including while already charging.
    bool observePolicy(const String& fresh);
    void tick(uint32_t now);
    const char* name() const;
    const char* reply() const;
    static const char* acceptedReply();

private:
    std::atomic<State> _state{State::Idle};
    std::atomic<bool> _earlierStartUnresolved{false};
    std::atomic<bool> _delayedStartRecovery{false};
    uint32_t _since = 0;
    State _recoveryFrom = State::Idle;
    int _settledStatus = -1;
    uint8_t _settledSamples = 0;
    bool _policyResume = false;
    bool _acknowledged = false;
    bool _policyCleared = false;
    uint8_t _policySamples = 0;
    // Fresh status confirmed charging since this START began (reset by begin).
    bool _chargingVerified = false;
};

}  // namespace wb_resume_guard
