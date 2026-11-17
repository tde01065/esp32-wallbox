#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

// Only the String operations used by the native-tested modules.
class String : public std::string {
public:
    using std::string::string;
    using std::string::operator=;
    String(int value) : std::string(std::to_string(value)) {}
    bool isEmpty() const { return empty(); }
    long toInt() const { return std::strtol(c_str(), nullptr, 10); }
};
