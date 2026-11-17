#include "wb_stop_guard.h"

#include <iostream>
#include <string>

int runResumeScenario(const std::string& scenario);
int runChargeScenario(const std::string& scenario);

int main(int argc, char** argv) {
    if (argc == 2) {
        const int result = runResumeScenario(argv[1]);
        return result == 2 ? runChargeScenario(argv[1]) : result;
    }
    if (argc != 5) return 2;
    using namespace wb_stop_guard;
    const std::string kindArg = argv[1];
    const Kind kind = kindArg == "start" ? Kind::Start
                    : kindArg == "stop" ? Kind::Stop : Kind::None;
    const bool recent = std::string(argv[2]) == "1";
    const bool legacy = std::string(argv[3]) == "1";
    const String reply(argv[4]);
    const Verdict verdict = decide(kind, recent, reply, legacy);
    std::cout << (verdict == Verdict::Send ? "send"
                : verdict == Verdict::Skip ? "skip" : "unreadable")
              << ' ' << (sessionStarted(reply) ? "started" : "not-started")
              << '\n';
}
