#include "bapi.h"
#include <cassert>
#include <string>

int main() {
    bapi::ResponseMatcher matcher;
    bapi::ResponseParser parser;
    assert(bapi::buildCmd("w_cha", "1", 42).find("\"id\":42") != String::npos);
    matcher.begin(42, 100, 50);
    for (const char* invalid : {"{}", "{\"r\":null}", "{\"id\":\"42\",\"r\":null}",
                                "{\"id\":true}", "{\"id\":41,\"r\":null}", "garbage"})
        assert(!matcher.accept(invalid, 110));
    assert(matcher.accept("{\"id\":42,\"r\":null}", 149));
    assert(!matcher.accept("{\"id\":42,\"r\":null}", 149));  // Duplicate.

    matcher.begin(43, 150, 50);
    assert(!matcher.accept("{\"id\":42,\"r\":null}", 151));  // Delayed previous reply.
    assert(matcher.accept("{\"id\":43,\"error\":{\"code\":6}}", 152));
    matcher.begin(44, UINT32_MAX - 10, 20);
    assert(!matcher.accept("{\"id\":44,\"r\":null}", 9));  // Exact wraparound deadline.
    matcher.begin(45, 200, 10);
    matcher.cancel();  // Timeout, write failure, disconnect, or canceled dispatch.
    assert(!matcher.accept("{\"id\":45,\"r\":null}", 201));
    matcher.begin(46, 210, 10);
    assert(!matcher.accept("{\"id\":45,\"r\":null}", 211));
    assert(matcher.accept("{\"id\":46,\"r\":{\"st\":4,\"cp\":0}}", 211));

    matcher.begin(47, 300, UINT32_MAX);
    assert(matcher.accept("{\"id\":47,\"r\":null}", 301));  // Reply during write.
    matcher.startTimeout(305, 10);
    assert(!matcher.accept("{\"id\":47,\"r\":null}", 306));  // Must not re-arm.

    // Same bytewise framing loop as production: mismatched and matching JSON
    // can be fragmented or coalesced within a single BLE notification.
    matcher.begin(48, 400, 50);
    parser.reset();
    const std::string chunks[] = {
        "{\"id\":47,\"r\":null}{\"id\":",
        "48,\"r\":{\"st\":4,\"cp\":0}}{\"id\":48,\"r\":null}"
    };
    unsigned matched = 0;
    for (const auto& chunk : chunks) {
        for (const char c : chunk) {
            const uint8_t byte = static_cast<uint8_t>(c);
            if (parser.feed(&byte, 1) && matcher.accept(parser.takeBuffer(), 401)) ++matched;
        }
    }
    assert(matched == 1);
}
