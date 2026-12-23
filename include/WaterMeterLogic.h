#pragma once

/**
 * @file WaterMeterLogic.h
 * @brief Pure logic of the water meter: no Arduino, no DomoticsCore.
 *
 * What is here builds on a PC too, so `pio test -e native` can test it
 * without a board. Keep hardware calls (millis, digitalRead, storage) out.
 */

#include <stdint.h>

// Bucket of the stableHighDiff histogram shown by `water_diag`.
// Buckets: [0-100ms], [100-200ms], [200-300ms], [300-500ms], [500-1000ms], [>1000ms]
static inline uint8_t getHistBucket(unsigned long ms) {
    if (ms < 100) return 0;
    if (ms < 200) return 1;
    if (ms < 300) return 2;
    if (ms < 500) return 3;
    if (ms < 1000) return 4;
    return 5;
}
