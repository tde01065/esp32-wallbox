#pragma once

struct NativeLog {
    template <typename... Args>
    void printf(const char*, Args...) {}
    void println(const char*) {}
};
extern NativeLog Log;
