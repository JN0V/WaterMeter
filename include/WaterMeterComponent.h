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
 * - Auto-save to NVS storage every 30s
 * - Event bus data publishing every 5s
 * - LED visual feedback (non-blocking)
 * - Console commands for status and reset
 *
 * Hardware:
 * - GPIO34: Pulse input via NPN transistor buffer
 *   - Sensor HIGH (3.5V, no magnet) → Transistor ON → GPIO34 LOW
 *   - Sensor LOW (0.2V, magnet) → Transistor OFF → GPIO34 HIGH (pull-up)
 * - GPIO32: Status LED (pulse indicator)
 *
 * Signal Flow:
 * - Magnet approaches → Sensor 3.5V→0.2V → ESP32 LOW→HIGH (ignored)
 * - Magnet leaves → Sensor 0.2V→3.5V → ESP32 HIGH→LOW = **COUNT** ✓
 *
 * Note: ISR and volatile variables must be GLOBAL to avoid
 * ESP32 IRAM linker issues with C++ class static members.
 */

#include <DomoticsCore/IComponent.h>
#include <DomoticsCore/Logger.h>
#include <DomoticsCore/Timer.h>
#include <DomoticsCore/Storage.h>
#include <DomoticsCore/Core.h>
#include <time.h>
#include "WaterMeterConfig.h"

using namespace DomoticsCore;

#ifndef WATER_METER_PULSE_TRACE_SIZE
#define WATER_METER_PULSE_TRACE_SIZE 256
#endif
using namespace DomoticsCore::Components;

// Water meter data for event bus
struct WaterMeterData {
    uint64_t pulseCount;
    uint64_t dailyLiters;
    uint64_t yearlyLiters;
    uint64_t totalLiters;
    double totalM3;
    double dailyM3;
    double yearlyM3;
};

// ISR globals - must be outside class to avoid IRAM issues
namespace {
    volatile uint64_t g_pulseCount = 0;
    volatile unsigned long g_lastPulseTime = 0;
    volatile bool g_newPulseDetected = false;
    volatile bool g_pulseIgnored = false;
    volatile unsigned long g_lastIgnoredTimeDiff = 0;
    volatile unsigned long g_bootTime = 0;           // Boot timestamp for initialization delay
    volatile bool g_initializationComplete = false;  // ISR enabled after delay
    volatile bool g_initJustCompleted = false;       // Flag to log init completion (non-ISR)

    // Config values used by ISR (set by component during begin())
    volatile uint8_t g_pulsePin = 34;                // Pin number for digitalRead in ISR
    volatile uint32_t g_pulseDebounceMs = 500;       // Debounce time
    volatile uint32_t g_pulseHighStableMs = 250;     // Stable HIGH time required
    volatile uint32_t g_pulseConfirmLowMs = 50;
    volatile uint32_t g_bootInitDelayMs = 3000;      // Boot init delay
    volatile unsigned long g_lastRisingTime = 0;     // Last time signal went HIGH

    // Diagnostic counters for rejected pulses
    volatile uint32_t g_rejectedDebounce = 0;        // Pulses rejected due to debounce
    volatile uint32_t g_rejectedStability = 0;       // Pulses rejected due to stability check
    volatile uint32_t g_rejectedBoot = 0;            // Pulses rejected during boot
    volatile uint32_t g_rejectedConfirm = 0;
    volatile unsigned long g_lastStableHighDiff = 0; // Last stability diff for logging

    // Histogram of stableHighDiff for ACCEPTED pulses (to analyze timing patterns)
    // Buckets: [0-100ms], [100-200ms], [200-300ms], [300-500ms], [500-1000ms], [>1000ms]
    volatile uint32_t g_histAccepted[6] = {0, 0, 0, 0, 0, 0};
    // Histogram of stableHighDiff for REJECTED pulses
    volatile uint32_t g_histRejected[6] = {0, 0, 0, 0, 0, 0};

    // Baseline counters since diagnostic reset/boot
    volatile uint64_t g_diagStartPulseCount = 0;
    volatile unsigned long g_diagStartMillis = 0;

    // Per-pulse trace ring buffer
    constexpr uint16_t g_pulseTraceSize = WATER_METER_PULSE_TRACE_SIZE;
    volatile uint32_t g_pulseTraceMs[g_pulseTraceSize] = {0};
    volatile uint32_t g_pulseTraceHighMs[g_pulseTraceSize] = {0};
    volatile uint16_t g_pulseTraceHead = 0;
    volatile uint16_t g_pulseTraceLen = 0;

    volatile bool g_pendingPulse = false;
    volatile unsigned long g_pendingPulseTime = 0;
    volatile unsigned long g_pendingPulseHighMs = 0;

    // Helper to get bucket index from stableHighDiff
    inline uint8_t getHistBucket(unsigned long ms) {
        if (ms < 100) return 0;
        if (ms < 200) return 1;
        if (ms < 300) return 2;
        if (ms < 500) return 3;
        if (ms < 1000) return 4;
        return 5;
    }
}

// ISR - global function that works
void IRAM_ATTR waterMeterPulseISR() {
    unsigned long currentTime = millis();
    int pinState = digitalRead(g_pulsePin);

    // Ignore pulses during initialization period (prevents boot false positives)
    if (!g_initializationComplete) {
        if (currentTime - g_bootTime < g_bootInitDelayMs) {
            g_rejectedBoot++;  // Count boot rejections
            return;
        }
        g_initializationComplete = true;
        g_initJustCompleted = true;  // Flag for logging in loop()
        // Initialize lastRisingTime to now to avoid immediate false trigger if we start LOW
        g_lastRisingTime = currentTime;
    }

    if (pinState == LOW) { // FALLING EDGE (Potential Pulse)
        unsigned long timeDiff = currentTime - g_lastPulseTime;
        unsigned long stableHighDiff = currentTime - g_lastRisingTime;

        // Valid pulse requires:
        // 1. Enough time since last pulse (Debounce)
        // 2. Signal was HIGH for enough time before this FALLING edge (Stability)
        if (!g_pendingPulse && timeDiff > g_pulseDebounceMs && stableHighDiff > g_pulseHighStableMs) {
            // Candidate pulse detected. Confirm in loop() that pin stays LOW for g_pulseConfirmLowMs.
            g_pendingPulse = true;
            g_pendingPulseTime = currentTime;
            g_pendingPulseHighMs = stableHighDiff;
            g_lastPulseTime = currentTime;
        } else {
            g_pulseIgnored = true;
            g_lastIgnoredTimeDiff = timeDiff;
            g_lastStableHighDiff = stableHighDiff;
            // Record rejected pulse timing
            g_histRejected[getHistBucket(stableHighDiff)]++;

            // Track WHY it was rejected
            if (timeDiff <= g_pulseDebounceMs) {
                g_rejectedDebounce++;
            } else {
                // timeDiff OK but stability failed
                g_rejectedStability++;
            }
        }
    } else { // RISING EDGE (Magnet leaving)
        g_lastRisingTime = currentTime;
    }
}

class WaterMeterComponent : public IComponent {
private:
    WaterMeterConfig config;

    // Runtime state data (not configuration)
    uint64_t dailyLiters = 0;
    uint64_t yearlyLiters = 0;
    int lastDay = -1;
    int lastYear = -1;

    // Non-blocking timers (initialized in constructor)
    Utils::NonBlockingDelay saveTimer;
    Utils::NonBlockingDelay publishTimer;
    Utils::NonBlockingDelay ledTimer;

public:
    /**
     * @brief Construct WaterMeter component with configuration
     * @param cfg WaterMeter configuration (uses defaults if not provided)
     */
    explicit WaterMeterComponent(const WaterMeterConfig& cfg = WaterMeterConfig())
        : config(cfg),
          saveTimer(cfg.saveIntervalMs),
          publishTimer(cfg.publishIntervalMs),
          ledTimer(cfg.ledFlashMs) {
        metadata.name = "WaterMeter";
        metadata.version = WATER_METER_VERSION;
        metadata.author = "JNOV";
        metadata.description = "Water meter pulse counter with DomoticsCore integration";
    }

    std::vector<Dependency> getDependencies() const override {
        return {
            {"Storage", false},  // Optional - persistent data storage
            {"NTP", false}       // Optional - for time-based resets
        };
    }

    ComponentStatus begin() override {
        if (!config.enabled) {
            DLOG_I(LOG_WATER, "WaterMeter disabled in configuration");
            setActive(false);
            return ComponentStatus::Success;
        }

        DLOG_I(LOG_WATER, "Initializing water meter (pin=%d, led=%d, L/pulse=%.1f)...",
               config.pulseInputPin, config.statusLedPin, config.litersPerPulse);

        // Update global ISR config values
        g_pulsePin = config.pulseInputPin;
        g_pulseDebounceMs = config.pulseDebounceMs;
        g_pulseHighStableMs = config.pulseHighStableMs;
        g_pulseConfirmLowMs = config.pulseConfirmLowMs;
        g_bootInitDelayMs = config.bootInitDelayMs;

        // GPIO setup
        pinMode(config.pulseInputPin, INPUT);
        pinMode(config.statusLedPin, OUTPUT);
        digitalWrite(config.statusLedPin, LOW);

        // Record boot time for initialization delay
        g_bootTime = millis();
        g_initializationComplete = false;

        // Read initial GPIO state (for diagnostics)
        int initialState = digitalRead(config.pulseInputPin);
        DLOG_I(LOG_WATER, "Initial GPIO state: %s (magnet %s sensor)",
               initialState ? "HIGH" : "LOW",
               initialState ? "NOT under" : "UNDER");

        // Let GPIO stabilize
        delay(100);

        // Attach interrupt (CHANGE to detect both edges for stability check)
        attachInterrupt(digitalPinToInterrupt(config.pulseInputPin), waterMeterPulseISR, CHANGE);
        DLOG_I(LOG_WATER, "Interrupt attached to GPIO %d (CHANGE mode for stability check)", config.pulseInputPin);
        DLOG_W(LOG_WATER, "⏳ Pulse detection disabled for %lu ms (boot protection)", config.bootInitDelayMs);

        setActive(true);

        // Load from storage if available
        loadFromStorage();

        g_diagStartPulseCount = g_pulseCount;
        g_diagStartMillis = millis();
        for (int i = 0; i < 6; i++) {
            g_histAccepted[i] = 0;
            g_histRejected[i] = 0;
        }
        g_rejectedDebounce = 0;
        g_rejectedStability = 0;
        g_rejectedBoot = 0;
        g_rejectedConfirm = 0;
        g_pulseTraceHead = 0;
        g_pulseTraceLen = 0;
        g_pendingPulse = false;

        DLOG_I(LOG_WATER, "Water meter ready: %llu pulses (%.3f m³)",
               g_pulseCount, g_pulseCount * config.litersPerPulse / 1000.0);
        return ComponentStatus::Success;
    }

    void loop() override {
        // Log initialization completion (outside ISR)
        if (g_initJustCompleted) {
            DLOG_I(LOG_SENSOR, "✓ Pulse detection enabled after %lu ms (boot protection complete)",
                   millis() - g_bootTime);
            g_initJustCompleted = false;
        }

        // Confirm candidate pulse (filters glitches)
        if (g_pendingPulse) {
            const unsigned long now = millis();
            if (now - g_pendingPulseTime >= g_pulseConfirmLowMs) {
                const int pinState = digitalRead(config.pulseInputPin);
                if (pinState == LOW) {
                    const unsigned long stableHigh = g_pendingPulseHighMs;
                    g_pulseCount++;
                    g_newPulseDetected = true;

                    g_histAccepted[getHistBucket(stableHigh)]++;

                    const uint16_t idx = g_pulseTraceHead;
                    g_pulseTraceMs[idx] = (uint32_t)(g_pendingPulseTime - g_diagStartMillis);
                    g_pulseTraceHighMs[idx] = (uint32_t)stableHigh;
                    g_pulseTraceHead = (uint16_t)((idx + 1) % g_pulseTraceSize);
                    if (g_pulseTraceLen < g_pulseTraceSize) {
                        g_pulseTraceLen++;
                    }
                } else {
                    g_rejectedConfirm++;
                }
                g_pendingPulse = false;
            }
        }

        // Handle new pulse from ISR
        if (g_newPulseDetected) {
            dailyLiters += static_cast<uint64_t>(config.litersPerPulse);
            yearlyLiters += static_cast<uint64_t>(config.litersPerPulse);

            DLOG_I(LOG_SENSOR, "PULSE: count=%llu, daily=%lluL, yearly=%lluL",
                   g_pulseCount, dailyLiters, yearlyLiters);

            // LED feedback - non-blocking
            if (config.enableLed) {
                digitalWrite(config.statusLedPin, HIGH);
                ledTimer.reset();
            }

            g_newPulseDetected = false;
        }

        // Turn off LED after timer
        if (config.enableLed && digitalRead(config.statusLedPin) == HIGH && ledTimer.isReady()) {
            digitalWrite(config.statusLedPin, LOW);
        }

        // Log ignored pulses with detailed reason
        if (g_pulseIgnored) {
            if (g_lastIgnoredTimeDiff <= g_pulseDebounceMs) {
                DLOG_W(LOG_SENSOR, "Pulse REJECTED (debounce): timeDiff=%lu ms < %lu ms",
                       g_lastIgnoredTimeDiff, g_pulseDebounceMs);
            } else {
                DLOG_W(LOG_SENSOR, "Pulse REJECTED (stability): stableHigh=%lu ms < %lu ms (timeDiff=%lu ms OK)",
                       g_lastStableHighDiff, g_pulseHighStableMs, g_lastIgnoredTimeDiff);
            }
            g_pulseIgnored = false;
        }

        // Check for daily/yearly reset (requires NTP)
        checkTimeBasedResets();

        // Auto-save with non-blocking timer
        if (saveTimer.isReady()) {
            saveToStorage();
        }

        // Publish data with non-blocking timer
        if (publishTimer.isReady()) {
            publishData();
        }
    }

    ComponentStatus shutdown() override {
        if (config.enabled) {
            detachInterrupt(digitalPinToInterrupt(config.pulseInputPin));
        }
        saveToStorage();
        setActive(false);
        DLOG_I(LOG_WATER, "Water meter shutdown");
        return ComponentStatus::Success;
    }

    WaterMeterData getData() const {
        WaterMeterData data;
        data.pulseCount = g_pulseCount;
        data.dailyLiters = dailyLiters;
        data.yearlyLiters = yearlyLiters;
        data.totalLiters = static_cast<uint64_t>(g_pulseCount * config.litersPerPulse);
        data.totalM3 = (g_pulseCount * config.litersPerPulse) / 1000.0;
        data.dailyM3 = dailyLiters / 1000.0;
        data.yearlyM3 = yearlyLiters / 1000.0;
        return data;
    }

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

    DiagnosticData getDiagnostics() const {
        DiagnosticData diag;
        diag.rejectedDebounce = g_rejectedDebounce;
        diag.rejectedStability = g_rejectedStability;
        diag.rejectedBoot = g_rejectedBoot;
        diag.rejectedConfirm = g_rejectedConfirm;
        diag.totalRejected = g_rejectedDebounce + g_rejectedStability + g_rejectedBoot + g_rejectedConfirm;

        uint32_t acceptedSinceReset = 0;
        for (int i = 0; i < 6; i++) {
            acceptedSinceReset += g_histAccepted[i];
        }
        diag.acceptedPulses = acceptedSinceReset;
        diag.totalPulseCount = g_pulseCount;

        uint64_t totalEvents = (uint64_t)diag.acceptedPulses + diag.totalRejected;
        diag.rejectionRate = (totalEvents > 0) ?
            (100.0f * diag.totalRejected / totalEvents) : 0.0f;

        // Copy histograms
        for (int i = 0; i < 6; i++) {
            diag.histAccepted[i] = g_histAccepted[i];
            diag.histRejected[i] = g_histRejected[i];
        }

        const unsigned long now = millis();
        diag.diagUptimeSeconds = (uint32_t)((now - g_diagStartMillis) / 1000UL);
        diag.pulseTraceLen = g_pulseTraceLen;

        return diag;
    }

    void resetDiagnostics() {
        g_diagStartPulseCount = g_pulseCount;
        g_diagStartMillis = millis();
        g_rejectedDebounce = 0;
        g_rejectedStability = 0;
        g_rejectedBoot = 0;
        g_rejectedConfirm = 0;
        for (int i = 0; i < 6; i++) {
            g_histAccepted[i] = 0;
            g_histRejected[i] = 0;
        }
        g_pulseTraceHead = 0;
        g_pulseTraceLen = 0;
        DLOG_I(LOG_WATER, "Diagnostic counters and histograms reset");
    }

    struct PulseTraceEntry {
        uint32_t ms;
        uint32_t highMs;
    };

    size_t copyRecentPulseTrace(PulseTraceEntry* out, size_t maxEntries) const {
        if (!out || maxEntries == 0) return 0;

        noInterrupts();
        const uint16_t len = g_pulseTraceLen;
        const uint16_t head = g_pulseTraceHead;
        interrupts();

        const uint16_t toCopy = (uint16_t)((maxEntries < len) ? maxEntries : len);
        if (toCopy == 0) return 0;

        for (uint16_t i = 0; i < toCopy; i++) {
            const uint16_t pos = (uint16_t)((head + g_pulseTraceSize - toCopy + i) % g_pulseTraceSize);
            noInterrupts();
            out[i].ms = g_pulseTraceMs[pos];
            out[i].highMs = g_pulseTraceHighMs[pos];
            interrupts();
        }
        return toCopy;
    }

    /**
     * @brief Get current component configuration
     * @return Current WaterMeterConfig
     */
    WaterMeterConfig getConfig() const {
        return config;
    }

    /**
     * @brief Update configuration after component creation
     * @param cfg New configuration
     *
     * Detects changes and applies them intelligently.
     * Only restarts if hardware configuration changed.
     */
    void setConfig(const WaterMeterConfig& cfg) {
        // Detect what changed
        bool hardwareChanged = (cfg.pulseInputPin != config.pulseInputPin) ||
                               (cfg.statusLedPin != config.statusLedPin);
        bool enabledChanged = (cfg.enabled != config.enabled);
        bool timersChanged = (cfg.saveIntervalMs != config.saveIntervalMs) ||
                            (cfg.publishIntervalMs != config.publishIntervalMs) ||
                            (cfg.ledFlashMs != config.ledFlashMs);

        DLOG_I(LOG_WATER, "Updating config: enabled=%d, pin=%d, led=%d, L/pulse=%.1f, highStable=%dms",
               cfg.enabled, cfg.pulseInputPin, cfg.statusLedPin, cfg.litersPerPulse, cfg.pulseHighStableMs);

        // Apply new config
        config = cfg;

        // Update ISR globals
        g_pulseDebounceMs = config.pulseDebounceMs;
        g_pulseHighStableMs = config.pulseHighStableMs;
        g_pulseConfirmLowMs = config.pulseConfirmLowMs;
        g_bootInitDelayMs = config.bootInitDelayMs;

        // Update timers if intervals changed
        if (timersChanged) {
            saveTimer = Utils::NonBlockingDelay(config.saveIntervalMs);
            publishTimer = Utils::NonBlockingDelay(config.publishIntervalMs);
            ledTimer = Utils::NonBlockingDelay(config.ledFlashMs);
            DLOG_I(LOG_WATER, "Timers updated: save=%lums, publish=%lums",
                   config.saveIntervalMs, config.publishIntervalMs);
        }

        // Restart if hardware config changed or enabled state changed
        if (hardwareChanged || enabledChanged) {
            DLOG_W(LOG_WATER, "Hardware config changed - restart required");
            shutdown();
            begin();
        }
    }

    void resetDaily() {
        dailyLiters = 0;
        saveToStorage();
        DLOG_I(LOG_WATER, "Daily counter reset");
    }

    void resetYearly() {
        yearlyLiters = 0;
        saveToStorage();
        DLOG_I(LOG_WATER, "Yearly counter reset");
    }

    void overridePulseCount(uint64_t newCount) {
        g_pulseCount = newCount;
        saveToStorage();
        DLOG_I(LOG_WATER, "Pulse count overridden to %llu (%.3f m³)",
               g_pulseCount, g_pulseCount * config.litersPerPulse / 1000.0);
    }

    void overrideDailyLiters(uint64_t newValue) {
        dailyLiters = newValue;
        saveToStorage();
        DLOG_I(LOG_WATER, "Daily liters overridden to %llu L (%.3f m³)",
               dailyLiters, dailyLiters / 1000.0);
    }

    void overrideYearlyLiters(uint64_t newValue) {
        yearlyLiters = newValue;
        saveToStorage();
        DLOG_I(LOG_WATER, "Yearly liters overridden to %llu L (%.3f m³)",
               yearlyLiters, yearlyLiters / 1000.0);
    }

private:
    void loadFromStorage() {
        auto* storage = getCore()->getComponent<Components::StorageComponent>("Storage");
        if (!storage) {
            DLOG_W(LOG_WATER, "Storage not available, using defaults");
            return;
        }

        // Load uint64_t using native v1.0.1+ support
        g_pulseCount = storage->getULong64("pulse_count", 0);
        dailyLiters = storage->getULong64("daily_liters", 0);
        yearlyLiters = storage->getULong64("yearly_liters", 0);

        DLOG_I(LOG_WATER, "Loaded from storage: %llu pulses, %lluL daily, %lluL yearly",
               g_pulseCount, dailyLiters, yearlyLiters);
    }

    void saveToStorage() {
        auto* storage = getCore()->getComponent<Components::StorageComponent>("Storage");
        if (!storage) {
            DLOG_W(LOG_WATER, "Storage not available, skipping save");
            return;
        }

        // Save uint64_t using native v1.0.1+ support
        storage->putULong64("pulse_count", g_pulseCount);
        storage->putULong64("daily_liters", dailyLiters);
        storage->putULong64("yearly_liters", yearlyLiters);

        DLOG_D(LOG_WATER, "Saved: %llu pulses, %lluL daily, %lluL yearly",
               g_pulseCount, dailyLiters, yearlyLiters);
    }

    void checkTimeBasedResets() {
        auto* ntp = getCore()->getComponent("NTP");
        if (!ntp || !ntp->isActive()) {
            return;  // NTP not ready
        }

        time_t now = time(nullptr);
        struct tm timeinfo;
        if (!localtime_r(&now, &timeinfo)) {
            return;  // Time not valid
        }

        int currentDay = timeinfo.tm_yday;   // Day of year (0-365)
        int currentYear = timeinfo.tm_year;  // Years since 1900

        // Daily reset at midnight (day changed)
        if (lastDay != -1 && currentDay != lastDay) {
            DLOG_I(LOG_WATER, "Daily reset triggered (day %d -> %d)", lastDay, currentDay);
            resetDaily();
        }
        lastDay = currentDay;

        // Yearly reset on January 1st (year changed)
        if (lastYear != -1 && currentYear != lastYear) {
            DLOG_I(LOG_WATER, "Yearly reset triggered (year %d -> %d)", lastYear + 1900, currentYear + 1900);
            resetYearly();
        }
        lastYear = currentYear;
    }

    void publishData() {
        WaterMeterData data = getData();
        emit("watermeter.data", data, false);

        DLOG_D(LOG_WATER, "Total: %.3f m³, Daily: %llu L, Yearly: %.3f m³",
               data.totalM3, data.dailyLiters, data.yearlyM3);
    }
};
