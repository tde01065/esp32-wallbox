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
    void toLowerCase() { for (char& c : *this) if (c >= 'A' && c <= 'Z') c += 32; }
    long toInt() const { return std::strtol(c_str(), nullptr, 10); }
    size_t write(uint8_t c) { push_back(static_cast<char>(c)); return 1; }
    size_t write(const uint8_t* data, size_t n) {
        append(reinterpret_cast<const char*>(data), n);
        return n;
    }
};
