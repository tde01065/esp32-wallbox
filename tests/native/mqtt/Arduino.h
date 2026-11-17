#pragma once
#include "../Arduino.h"
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <algorithm>
using byte = uint8_t;
using boolean = bool;
extern uint32_t mqttNow;
inline uint32_t millis() { return mqttNow++; }
inline void yield() {}
inline uint8_t pgm_read_byte_near(const void* ptr) { return *static_cast<const uint8_t*>(ptr); }
using std::min;
