#pragma once

/**
 * @file WaterMeterComponent.h
 * @brief ESP32 Water Meter Component with pulse counting
 *
 * Features:
 * - Magnetic sensor pulse detection via NPN transistor (inverted signal)
 * - FALLING edge detection = magnet LEAVING sensor (1 liter complete)
 * - Boot initialization delay (no counting for 3 seconds after power-on)
 * - Hardware debounce + software debounce (configurable)
 * - Daily/Yearly consumption tracking
 * - Flow in litres per minute, from the last two pulses
 * - Auto-save to NVS storage every 30s
 * - Event bus data publishing every 5s
 * - LED visual feedback (non-blocking)
 * - Console commands for status and reset
 *
 * Hardware:
 * - GPIO34: Pulse input via NPN transistor buffer
 *   - Sensor HIGH (3.5V, no magnet) -> Transistor ON -> GPIO34 LOW
 *   - Sensor LOW (0.2V, magnet) -> Transistor OFF -> GPIO34 HIGH (pull-up)
 * - GPIO32: Status LED (pulse indicator)
 *
 * Signal Flow:
 * - Magnet approaches -> Sensor 3.5V->0.2V -> ESP32 LOW->HIGH (ignored)
 * - Magnet leaves -> Sensor 0.2V->3.5V -> ESP32 HIGH->LOW = **COUNT**
 *
 * Note: ISR globals and ISR function live in WaterMeterComponent.cpp
 * to avoid multiple-definition linker errors if this header is
 * included from more than one translation unit.
 */

#include <DomoticsCore/IComponent.h>
#include <DomoticsCore/Timer.h>
#include "WaterMeterConfig.h"

using namespace DomoticsCore;
using namespace DomoticsCore::Components;

#ifndef WATER_METER_PULSE_TRACE_SIZE
#define WATER_METER_PULSE_TRACE_SIZE 256
#endif

// Water meter data for event bus
struct WaterMeterData {
    uint64_t pulseCount;
    uint64_t dailyLiters;
    uint64_t yearlyLiters;
    uint64_t totalLiters;
    double totalM3;
    double dailyM3;
    double yearlyM3;
    float flowLitersPerMinute;  // current flow, L/min (0 when stopped)
};

class WaterMeterComponent : public IComponent {
public:
    /**
     * @brief Diagnostic data for debugging pulse rejection issues
     */
    struct DiagnosticData {
        uint32_t rejectedDebounce;   // Pulses rejected: too fast (< debounceMs)
        uint32_t rejectedStability;  // Pulses rejected: signal not stable HIGH long enough
        uint32_t rejectedBoot;       // Pulses rejected during boot delay
        uint32_t rejectedConfirm;    // Candidate pulses rejected by LOW confirmation
        uint32_t totalRejected;      // Total rejected
        uint32_t acceptedPulses;     // Accepted pulses since diag reset
        uint64_t totalPulseCount;    // Total pulses (persisted)
        float rejectionRate;         // Percentage of rejected pulses

        // Histogram of stableHighDiff (ms) for timing analysis
        // Buckets: [0-100], [100-200], [200-300], [300-500], [500-1000], [>1000]
        uint32_t histAccepted[6];    // Timing distribution of accepted pulses
        uint32_t histRejected[6];    // Timing distribution of rejected pulses
        uint32_t diagUptimeSeconds;  // Time since diag reset
        uint16_t pulseTraceLen;      // Current stored pulse trace length
    };

    struct PulseTraceEntry {
        uint32_t ms;
        uint32_t highMs;
    };

    explicit WaterMeterComponent(const WaterMeterConfig& cfg = WaterMeterConfig());

    std::vector<Dependency> getDependencies() const override;
    ComponentStatus begin() override;
    void loop() override;
    ComponentStatus shutdown() override;

    WaterMeterData getData() const;
    DiagnosticData getDiagnostics() const;
    void resetDiagnostics();
    size_t copyRecentPulseTrace(PulseTraceEntry* out, size_t maxEntries) const;

    WaterMeterConfig getConfig() const;
    void setConfig(const WaterMeterConfig& cfg);

    void resetDaily();
    void resetYearly();
    void overridePulseCount(uint64_t newCount);
    void overrideDailyLiters(uint64_t newValue);
    void overrideYearlyLiters(uint64_t newValue);

private:
    WaterMeterConfig config;

    // Runtime state data (not configuration)
    uint64_t dailyLiters = 0;
    uint64_t yearlyLiters = 0;
    // Date the daily/yearly counters are counted for, saved beside them
    // (keys counter_year / counter_day): full year and day of the year
    // from 0 (tm_yday); -1 while no set clock has given it.
    int lastDay = -1;
    int lastYear = -1;

    // Non-blocking timers (initialized in constructor)
    Utils::NonBlockingDelay saveTimer;
    Utils::NonBlockingDelay publishTimer;
    Utils::NonBlockingDelay ledTimer;

    void loadFromStorage();
    void saveToStorage();
    void checkTimeBasedResets();
    void publishData();
};
