#pragma once

/**
 * @file Arduino.h (native tests only)
 * @brief The Arduino calls src/WaterMeterComponent.cpp makes, on a PC.
 *
 * Found first by `pio test -e native` (build_flags -I test/native); the
 * board build never sees it. String, HIGH/LOW and the GPIO stubs come from
 * DomoticsCore's host stubs (Platform_Stub.h); this file puts them in the
 * global namespace, as the Arduino core does, and adds what the stubs lack:
 * interrupts, which a PC test never raises.
 */

#include <stdint.h>
#include <DomoticsCore/Platform_HAL.h>

#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

#ifndef CHANGE
#define CHANGE 1
#define FALLING 2
#define RISING 3
#endif

inline unsigned long millis() { return DomoticsCore::HAL::Platform::getMillis(); }
inline void delay(unsigned long ms) { DomoticsCore::HAL::Platform::delayMs(ms); }

inline void pinMode(uint8_t pin, uint8_t mode) { DomoticsCore::HAL::Platform::pinMode(pin, mode); }
inline void digitalWrite(uint8_t pin, uint8_t value) { DomoticsCore::HAL::Platform::digitalWrite(pin, value); }
inline int digitalRead(uint8_t pin) { return DomoticsCore::HAL::Platform::digitalRead(pin); }

inline int digitalPinToInterrupt(uint8_t pin) { return pin; }
inline void attachInterrupt(int, void (*)(), int) {}
inline void detachInterrupt(int) {}
inline void noInterrupts() {}
inline void interrupts() {}
