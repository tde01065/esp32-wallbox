#include "wb_resume_guard.h"
#include "wb_stop_guard.h"
#include "wb_cmd.h"
#include "wb_ble.h"
#include "wb_log.h"

#include <cassert>
#include <string>

WallboxBLE wallboxBLE;
NativeLog Log;
uint64_t nativeNow = 1000;

using wb_resume_guard::Guard;
using wb_stop_guard::Kind;
using wb_stop_guard::Verdict;
static const char* ack = "{\"r\":null,\"error\":null}";
static const char* paused = "{\"r\":{\"st\":4,\"cp\":0}}";
static const char* waiting = "{\"r\":{\"st\":2,\"cp\":0}}";
static const char* charging = "{\"r\":{\"st\":1,\"cp\":2.46}}";

static wb_cmd::Plan plan(const char* action) {
    return wb_cmd::buildCommand(action, "", "", "", "");
}

int runResumeScenario(const std::string& scenario) {
    Guard g;
    if (scenario == "delayed-resume") {
        assert(g.startAction(true) == Guard::StartAction::Resume);
        assert(g.begin(100));
        assert(g.complete(ack));
        assert(std::string(g.acceptedReply()).find("\"accepted\"") != std::string::npos);
        assert(!g.observe(paused));
        g.tick(59100);
        assert(g.state() == Guard::State::Pending);
        assert(!g.observe(waiting));
        assert(g.blocksStart());
        assert(!g.observe(charging));
        assert(g.state() == Guard::State::Charging);
        assert(!g.blocksStart());
        assert(std::string(g.reply()).find("\"charging\"") != std::string::npos);
    } else if (scenario == "duplicate-on") {
        wallboxBLE.paused = true;
        auto p = plan("start");
        assert(p.outcome == wb_cmd::Plan::ENQUEUE);
        assert(p.met == "s_cmode" && p.par == "{\"mode\":0}");
        assert(g.begin(0) && g.complete(ack));
        for (bool overrideActive : {true, false}) {
            wallboxBLE.paused = overrideActive;
            wallboxBLE.blocked = g.blocksStart();
            p = plan("start");
            assert(p.outcome == wb_cmd::Plan::ENQUEUE);
            assert(g.startAction(overrideActive) == Guard::StartAction::Block);
            assert(!g.begin(60000));
            const auto resume = plan("resume");
            assert(resume.met == "s_cmode");
            assert(!g.begin(60000));
        }
        g.tick(60001);
        assert(g.blocksStart());  // The old 20-second start window is irrelevant.
    } else if (scenario == "stop-pending") {
        assert(g.begin(0) && g.complete(ack));
        g.requestStop(1000);
        wallboxBLE.blocked = g.blocksStart();
        const auto p = plan("stop");
        assert(p.outcome == wb_cmd::Plan::ENQUEUE && p.met == "w_cha" && p.par == "2");
        assert(g.stopPending());
        assert(!g.observe(paused));
        assert(wb_stop_guard::decide(Kind::Stop, false, paused, false) == Verdict::Skip);
        assert(g.startAction(false) == Guard::StartAction::Block);
        assert(!g.begin(2000));  // Resume/ON cannot undo a pending stop.
        g.tick(1000 + Guard::kUnresolvedMs);
        assert(g.state() == Guard::State::StopUnresolved);
        assert(g.observe(waiting));
        assert(wb_stop_guard::decide(Kind::Stop, false, waiting, false) == Verdict::Send);
        g.stopped(ack, 130000);
        assert(g.state() == Guard::State::Stopping);
        assert(!g.observe(waiting));
        assert(g.blocksStart());
        assert(!g.observe(paused));
        assert(g.blocksStart());
        assert(!g.observe(paused));
        assert(g.state() == Guard::State::Idle);
    } else if (scenario == "resume-failure") {
        for (const char* reply : {"", "garbage", "{}", "{\"error\":null}",
                                  "{\"error\":{\"code\":6},\"r\":null}"}) {
            Guard failed;
            assert(failed.begin(0));
            assert(!failed.complete(reply));
            failed.tick(300000);
            assert(failed.state() == Guard::State::Failed);
            assert(!failed.begin(300001));
            assert(failed.startAction(false) == Guard::StartAction::Block);
            assert(!failed.observe(paused));
            assert(failed.blocksStart());
            assert(std::string(failed.reply()).find("\"error\"") != std::string::npos);
            assert(!failed.observe(charging));
            assert(failed.state() == Guard::State::Charging);
        }
    } else if (scenario == "unresolved") {
        const uint32_t start = UINT32_MAX - 1000;
        assert(g.begin(start) && g.complete(ack));
        g.tick(start + Guard::kUnresolvedMs - 1);
        assert(g.state() == Guard::State::Pending);
        g.tick(start + Guard::kUnresolvedMs);
        assert(g.state() == Guard::State::Unresolved);
        assert(!g.observe(paused));
        assert(!g.begin(400000));
        assert(g.startAction(false) == Guard::StartAction::Block);
        assert(std::string(g.reply()).find("\"error\"") != std::string::npos);
        assert(!g.observe(charging));  // Late real evidence can resolve it.
        assert(g.state() == Guard::State::Charging);
    } else if (scenario == "existing-paths-and-admission") {
        assert(g.startAction(false) == Guard::StartAction::Start);
        auto p = plan("start");
        assert(p.met == "w_cha" && p.par == "1");
        wallboxBLE.paused = true;
        p = plan("start");
        assert(p.met == "s_cmode" && p.par == "{\"mode\":0}");
        // Planning/admission do not mutate the interlock. If queue admission
        // fails, no follow-up w_cha or defensive-stop request has been queued.
        assert(g.state() == Guard::State::Idle);
        p = plan("resume");
        assert(p.met == "s_cmode");
        assert(g.state() == Guard::State::Idle);
        wallboxBLE.charging = true;
        assert(plan("start").outcome == wb_cmd::Plan::RESPOND);
        p = plan("stop");
        assert(p.met == "w_cha" && p.par == "2");
        wallboxBLE.plus = true;
        assert(plan("stop").par == "0");
        wallboxBLE.charging = false;
        assert(plan("stop").outcome == wb_cmd::Plan::ENQUEUE);
        assert(wb_stop_guard::decide(Kind::Start, false, paused, false) == Verdict::Send);
        assert(wb_stop_guard::decide(Kind::Start, false, waiting, false) == Verdict::Skip);
        assert(wb_stop_guard::decide(Kind::Stop, false, charging, false) == Verdict::Send);
        assert(wb_stop_guard::decide(Kind::Stop, true, charging, false) == Verdict::Skip);
        assert(wb_stop_guard::decide(Kind::Stop, false, "{}", false) == Verdict::Unreadable);
    } else if (scenario == "stop-failure") {
        assert(g.begin(0) && g.complete(ack));
        g.requestStop(1);
        assert(g.observe(charging));
        g.stopped("", 2);
        assert(g.state() == Guard::State::StopFailed);
        assert(!g.observe(charging));  // No automatic toggle retry after a lost ACK.
        assert(!g.observe(paused));
        assert(g.blocksStart());
        g.requestStop(20000);
        assert(g.state() == Guard::State::StopFailed);
        assert(!g.observe(charging));
    } else if (scenario == "invalid-observations") {
        assert(g.begin(0) && g.complete(ack));
        for (const char* status : {"", "{}", "{\"r\":{\"st\":1,\"cp\":null}}",
                                   "{\"error\":{\"code\":6},\"r\":{\"st\":1}}",
                                   "{\"r\":{\"st\":4,\"cp\":\"2.46\"}}"}) {
            assert(!g.observe(status));
            assert(g.state() == Guard::State::Pending);
            assert(!wb_stop_guard::sessionNotStarted(status));
            assert(!wb_stop_guard::sessionCharging(status));
        }
        assert(!g.observe("{\"r\":{\"st\":4,\"cp\":0.5}}"));
        assert(g.state() == Guard::State::Charging);
        assert(wb_resume_guard::isResumeCommand("s_cmode", "{\"mode\":0}"));
        assert(!wb_resume_guard::isResumeCommand("s_cmode", "{\"mode\":1}"));
        assert(!wb_resume_guard::isResumeCommand("s_cmode", "{\"mode\":false}"));
        assert(!wb_resume_guard::isResumeCommand("w_cha", "1"));
    } else if (scenario == "m3-f09-guard") {
        const char* automatic = "{\"r\":{\"control_mode\":0}}";
        const char* overridden = "{\"r\":{\"control_mode\":1}}";
        // B: verified charging, settled external stop, then the override.
        assert(g.begin(0, true) && g.complete(ack));
        assert(!g.observePolicy(automatic) && g.observePolicy(automatic));
        assert(g.state() == Guard::State::PolicyWaiting);
        assert(!g.observe(charging));
        assert(g.state() == Guard::State::Charging);
        assert(!g.observe(paused) && !g.observe(paused));
        assert(g.state() == Guard::State::PolicyWaiting);
        assert(g.observePolicy(overridden));
        assert(g.state() == Guard::State::Idle);
        assert(g.startAction(true) == Guard::StartAction::Resume);
        // A: identical readings without verified charging stay unresolved.
        Guard a;
        assert(a.begin(0, true) && a.complete(ack));
        assert(!a.observePolicy(automatic) && a.observePolicy(automatic));
        assert(!a.observe(paused) && !a.observe(paused));
        assert(a.observePolicy(overridden));
        assert(a.state() == Guard::State::Unresolved);
        a.tick(UINT32_MAX);
        assert(a.blocksStart());
        // A new START discards the previous lifecycle's verification.
        assert(g.begin(1000, true) && g.complete(ack));
        assert(!g.observePolicy(automatic) && g.observePolicy(automatic));
        assert(!g.observe(paused) && !g.observe(paused));
        assert(g.observePolicy(overridden));
        assert(g.state() == Guard::State::Unresolved);
    } else {
        return 2;
    }
    return 0;
}
