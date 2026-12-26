/**
 * @file main.cpp
 * @brief ESP32 Water Meter Application
 * @version WATER_METER_VERSION (see WaterMeterConfig.h)
 *
 * Full-featured IoT water meter using DomoticsCore:
 * - WiFi with AP fallback
 * - WebUI on port 80
 * - MQTT publishing (EventBus-based)
 * - Home Assistant integration (auto-discovery)
 * - Telnet console (port 23)
 * - OTA updates
 * - NTP time sync
 *
 * Hardware: ESP32 with magnetic pulse sensor on GPIO34
 */

#include <Arduino.h>
#include <string.h>
#include <DomoticsCore/System.h>
#include <DomoticsCore/Logger.h>
#include <DomoticsCore/Wifi.h>
#include <DomoticsCore/WebUI.h>
#include <DomoticsCore/MQTT.h>
#include <DomoticsCore/HomeAssistant.h>
#include <DomoticsCore/Timer.h>
#include "WaterMeterComponent.h"
#include "WaterMeterWebUI.h"

using namespace DomoticsCore;
using namespace DomoticsCore::Components;

#define LOG_APP "APP"

// Global instances
System* domotics = nullptr;
WaterMeterComponent* waterMeter = nullptr;
HomeAssistant::HomeAssistantComponent* haPtr = nullptr;
MQTTComponent* mqttPtr = nullptr;

// State tracking for HA
bool initialStatePublished = false;

void setup() {
    Serial.begin(115200);
    delay(100);  // Brief delay for serial

    // DomoticsCore full stack configuration
    SystemConfig config = SystemConfig::fullStack();
    config.deviceName = "WaterMeter-ESP32";
    config.wifiSSID = "";         // Empty = AP mode (SSID: WaterMeter-ESP32-XXXX)
    config.wifiPassword = "";     // Empty = open network (no password)
    config.storageNamespace = "watermeter";  // Isolated NVS namespace
    config.ledPin = 2;            // System status LED (built-in)

    // MQTT configuration (like FullStack example)
    config.mqttBroker = "";                 // Your MQTT broker IP (empty = no MQTT)
    config.mqttPort = 1883;
    config.mqttUser = "";                  // Empty if no auth
    config.mqttPassword = "";              // Empty if no auth
    config.mqttClientId = config.deviceName;

    domotics = new System(config);

    // Add WaterMeter component (can be before or after begin() thanks to lazy Core injection)
    waterMeter = new WaterMeterComponent();
    domotics->getCore().addComponent(std::unique_ptr<WaterMeterComponent>(waterMeter));

    if (!domotics->begin()) {
        DLOG_E(LOG_APP, "System initialization failed!");
        while(1) {
            domotics->loop();
            yield();  // Non-blocking, feeds watchdog
        }
    }

    // Register WaterMeter WebUI provider
    auto* webui = domotics->getCore().getComponent<WebUIComponent>("WebUI");
    if (webui && waterMeter) {
        webui->registerProviderWithComponent(new WaterMeterWebUIProvider(waterMeter), waterMeter);
        DLOG_I(LOG_APP, "✓ WaterMeter WebUI provider registered");
    }

    // ========================================================================
    // HOME ASSISTANT INTEGRATION
    // ========================================================================
    // v1.2.1: HomeAssistant uses EventBus for MQTT (no direct dependency)
    // System.h orchestrates: WiFi → MQTT → HA Discovery → NTP

    // Get component references
    mqttPtr = domotics->getCore().getComponent<MQTTComponent>("MQTT");
    haPtr = domotics->getCore().getComponent<HomeAssistant::HomeAssistantComponent>("HomeAssistant");

    if (haPtr && mqttPtr) {
        DLOG_I(LOG_APP, "Setting up Home Assistant entities...");

        // Water meter sensors
        // Total counters need "total_increasing" state class for HA Energy Dashboard
        haPtr->addSensor("total_volume", "Total Water Volume", "m³", "water", "mdi:water-outline", "total_increasing");
        haPtr->addSensor("total_liters", "Total Liters", "L", "water", "mdi:water-outline", "total_increasing");

        // Daily/Yearly are also totals that reset, so they are also "total_increasing" (HA handles resets automatically)
        haPtr->addSensor("daily_volume", "Daily Consumption", "m³", "water", "mdi:water-outline", "total_increasing");
        haPtr->addSensor("daily_liters", "Daily Liters", "L", "water", "mdi:water-outline", "total_increasing");
        haPtr->addSensor("yearly_volume", "Yearly Consumption", "m³", "water", "mdi:water-pump", "total_increasing");
        haPtr->addSensor("yearly_liters", "Yearly Liters", "L", "water", "mdi:water-pump", "total_increasing");

        haPtr->addSensor("pulse_count", "Total Pulses", "", "", "mdi:counter", "total_increasing");

        // Current flow, from the last two pulses: a tap left open or a leak shows within the minute
        haPtr->addSensor("flow_rate", "Water Flow", "L/min", "volume_flow_rate", "mdi:waves", "measurement");

        // System sensors
        haPtr->addSensor("wifi_signal", "WiFi Signal", "dBm", "signal_strength", "mdi:wifi");
        haPtr->addSensor("uptime", "Uptime", "s", "", "mdi:clock-outline");

        // Reset buttons. Since DomoticsCore 2.x the entity is declared here and
        // the press arrives on the EventBus as ha/command, so the handlers live
        // in one place below rather than next to each declaration.
        haPtr->addButton("reset_daily", "Reset Daily Counter", "mdi:refresh");
        haPtr->addButton("reset_yearly", "Reset Yearly Counter", "mdi:calendar-refresh");
        haPtr->addButton("restart", "Restart Device", "mdi:restart");

        domotics->getCore().getEventBus().subscribe(
            HAEvents::EVENT_COMMAND,
            [](const void* payload) {
                const auto* cmd = static_cast<const HAEvents::HACommandEvent*>(payload);
                if (!cmd || strcmp(cmd->component, "button") != 0) return;

                if (strcmp(cmd->entityId, "reset_daily") == 0) {
                    if (waterMeter) {
                        waterMeter->resetDaily();
                        DLOG_I(LOG_APP, "Daily counter reset from Home Assistant");
                    }
                } else if (strcmp(cmd->entityId, "reset_yearly") == 0) {
                    if (waterMeter) {
                        waterMeter->resetYearly();
                        DLOG_I(LOG_APP, "Yearly counter reset from Home Assistant");
                    }
                } else if (strcmp(cmd->entityId, "restart") == 0) {
                    DLOG_I(LOG_APP, "Restart requested from Home Assistant");
                    delay(1000);
                    ESP.restart();
                }
            });

        DLOG_I(LOG_APP, "✓ Home Assistant entities created (%d entities)",
               haPtr->getStatistics().entityCount);

        // v1.2.1: Discovery is AUTOMATICALLY published via EventBus orchestration:
        // WiFi Connected → MQTT Connect → HA Discovery → NTP Sync
        // No manual discovery needed - works immediately after WebUI config!
        DLOG_I(LOG_APP, "✓ Discovery will auto-publish when MQTT connects (EventBus orchestration)");
    } else {
        if (!haPtr) {
            DLOG_W(LOG_APP, "⚠️  Home Assistant component not available");
            DLOG_I(LOG_APP, "   Configure MQTT broker in WebUI to enable HA integration");
        }
    }

    // ========================================================================
    // EVENTBUS INTEGRATION (v1.2.1)
    // ========================================================================
    // Listen to MQTT events for better integration
    domotics->getCore().on<bool>("mqtt/connected", [](const bool&) {
        DLOG_I(LOG_APP, "🔗 MQTT connected via EventBus - WaterMeter ready for HA discovery");
        initialStatePublished = false;  // Force re-publication on reconnect
    });

    domotics->getCore().on<bool>("mqtt/disconnected", [](const bool&) {
        DLOG_W(LOG_APP, "🔌 MQTT disconnected via EventBus");
    });

    DLOG_I(LOG_APP, "=== WaterMeter v" WATER_METER_VERSION " Ready ===");
    DLOG_I(LOG_APP, "WebUI: http://watermeter-esp32.local or http://192.168.4.1");
    DLOG_I(LOG_APP, "Console: telnet IP_ADDRESS (commands: water, reset_daily, reset_yearly)");

    // Register console commands for water meter
    domotics->registerCommand("water", [](const String& args) {
        if (!waterMeter) return String("ERROR: WaterMeter not initialized\n");

        WaterMeterData data = waterMeter->getData();
        String output;
        output.reserve(300);
        output += "=== Water Meter Status ===\n";
        output += "Total:   " + String(data.totalM3, 3) + " m³ (" + String(data.pulseCount) + " pulses)\n";
        output += "Daily:   " + String(data.dailyM3, 3) + " m³ (" + String(data.dailyLiters) + " L)\n";
        output += "Yearly:  " + String(data.yearlyM3, 3) + " m³ (" + String(data.yearlyLiters) + " L)\n";
        output += "Flow:    " + String(data.flowLitersPerMinute, 1) + " L/min\n";
        output += "\nCommands: water, water_diag, reset_daily, reset_yearly\n";
        return output;
    });

    domotics->registerCommand("reset_daily", [](const String& args) {
        if (!waterMeter) return String("ERROR: WaterMeter not initialized\n");
        waterMeter->resetDaily();
        return String("Daily counter reset to 0\n");
    });

    domotics->registerCommand("reset_yearly", [](const String& args) {
        if (!waterMeter) return String("ERROR: WaterMeter not initialized\n");
        waterMeter->resetYearly();
        return String("Yearly counter reset to 0\n");
    });

    // Diagnostic command to analyze pulse rejection
    domotics->registerCommand("water_diag", [](const String& args) {
        if (!waterMeter) return String("ERROR: WaterMeter not initialized\n");

        auto diag = waterMeter->getDiagnostics();
        auto cfg = waterMeter->getConfig();

        // Bucket labels for histogram
        const char* bucketLabels[] = {"0-100", "100-200", "200-300", "300-500", "500-1000", ">1000"};

        String output;
        output.reserve(800);
        output += "=== Pulse Rejection Diagnostics ===\n";
        output += "Config:\n";
        output += "  Debounce threshold: " + String(cfg.pulseDebounceMs) + " ms\n";
        output += "  Stability threshold: " + String(cfg.pulseHighStableMs) + " ms\n";
        output += "\nCounters (since diag reset):\n";
        output += "  Accepted pulses:     " + String(diag.acceptedPulses) + "\n";
        output += "  Rejected (debounce): " + String(diag.rejectedDebounce) + " (pulses too fast)\n";
        output += "  Rejected (stability):" + String(diag.rejectedStability) + " (signal not stable)\n";
        output += "  Rejected (confirm):  " + String(diag.rejectedConfirm) + " (did not stay LOW)\n";
        output += "  Rejected (boot):     " + String(diag.rejectedBoot) + " (during 3s boot delay)\n";
        output += "  Total rejected:      " + String(diag.totalRejected) + "\n";
        output += "  Rejection rate:      " + String(diag.rejectionRate, 2) + "%\n";
        output += "\nGlobal counters:\n";
        output += "  Total pulse count:   " + String((uint32_t)diag.totalPulseCount) + "\n";
        output += "  Diag uptime:         " + String(diag.diagUptimeSeconds) + " s\n";
        output += "  Pulse trace stored:  " + String(diag.pulseTraceLen) + "\n";

        output += "\nHistogram: stableHighDiff (ms)\n";
        output += "  Range(ms)  | Accepted | Rejected\n";
        output += "  -----------|----------|----------\n";
        for (int i = 0; i < 6; i++) {
            output += "  " + String(bucketLabels[i]);
            // Pad to align columns
            for (size_t j = strlen(bucketLabels[i]); j < 8; j++) output += " ";
            output += " | " + String(diag.histAccepted[i]);
            // Pad accepted column
            String accStr = String(diag.histAccepted[i]);
            for (size_t j = accStr.length(); j < 8; j++) output += " ";
            output += " | " + String(diag.histRejected[i]) + "\n";
        }

        output += "\nCommands: water_diag, water_diag_reset, water_trace [N]\n";
        return output;
    });

    domotics->registerCommand("water_trace", [](const String& args) {
        if (!waterMeter) return String("ERROR: WaterMeter not initialized\n");

        int requested = args.toInt();
        if (requested <= 0) requested = 50;
        if (requested > 200) requested = 200;

        WaterMeterComponent::PulseTraceEntry entries[200];
        size_t count = waterMeter->copyRecentPulseTrace(entries, (size_t)requested);

        String output;
        output.reserve(32 * requested);
        output += "=== Pulse Trace (most recent) ===\n";
        output += "Format: index, millis, delta_ms, stableHigh_ms\n";
        if (count == 0) {
            output += "(no pulses stored)\n";
            return output;
        }

        uint32_t prevMs = 0;
        for (size_t i = 0; i < count; i++) {
            uint32_t ms = entries[i].ms;
            uint32_t dt = (i == 0) ? 0 : (ms - prevMs);
            prevMs = ms;
            output += String((int)i) + "," + String(ms) + "," + String(dt) + "," + String(entries[i].highMs) + "\n";
        }

        output += "\nTip: run water_diag_reset before starting a measurement window\n";
        return output;
    });

    domotics->registerCommand("water_diag_reset", [](const String& args) {
        if (!waterMeter) return String("ERROR: WaterMeter not initialized\n");
        waterMeter->resetDiagnostics();
        return String("Diagnostic counters, histograms and pulse trace reset\n");
    });
}

// Non-blocking timer for MQTT publishing
Utils::NonBlockingDelay mqttPublishTimer(60000);  // 60 seconds (water consumption changes slowly)
// Flow between two full publishes: every 10 seconds, only when its figure
// rounded to 0.1 L/min differs from the last one published.
Utils::NonBlockingDelay flowPublishTimer(10000);
static long lastPublishedFlowTenths = -1;  // -1: none published yet

// The flow rounded to 0.1 L/min, in tenths.
static long flowTenths(float litersPerMinute) {
    return lroundf(litersPerMinute * 10.0f);
}

static void publishFlow(float litersPerMinute) {
    haPtr->publishState("flow_rate", String(litersPerMinute, 1));
    lastPublishedFlowTenths = flowTenths(litersPerMinute);
}

void loop() {
    // DomoticsCore System handles everything
    // WaterMeter component loop is called automatically
    domotics->loop();

    // ========================================================================
    // PUBLISH INITIAL STATE (once HA is ready)
    // ========================================================================
    if (!initialStatePublished && haPtr && haPtr->isReady() && waterMeter) {
        WaterMeterData data = waterMeter->getData();

        // Publish all water meter values
        // Use String() for uint64_t counters to avoid float precision loss (>16M)
        haPtr->publishState("total_volume", (float)data.totalM3);
        haPtr->publishState("total_liters", String(data.totalLiters));
        haPtr->publishState("daily_volume", (float)data.dailyM3);
        haPtr->publishState("daily_liters", String(data.dailyLiters));
        haPtr->publishState("yearly_volume", (float)data.yearlyM3);
        haPtr->publishState("yearly_liters", String(data.yearlyLiters));
        haPtr->publishState("pulse_count", String(data.pulseCount));
        publishFlow(data.flowLitersPerMinute);

        initialStatePublished = true;
        DLOG_I(LOG_APP, "✓ Published initial water meter state to Home Assistant");
    }

    // ========================================================================
    // MQTT STATE PUBLISHING (to Home Assistant)
    // ========================================================================
    if (mqttPublishTimer.isReady() && haPtr && haPtr->isMQTTConnected() && waterMeter) {
        WaterMeterData data = waterMeter->getData();

        // Publish water meter data
        // Use String() for uint64_t counters to avoid float precision loss (>16M)
        haPtr->publishState("total_volume", (float)data.totalM3);
        haPtr->publishState("total_liters", String(data.totalLiters));
        haPtr->publishState("daily_volume", (float)data.dailyM3);
        haPtr->publishState("daily_liters", String(data.dailyLiters));
        haPtr->publishState("yearly_volume", (float)data.yearlyM3);
        haPtr->publishState("yearly_liters", String(data.yearlyLiters));
        haPtr->publishState("pulse_count", String(data.pulseCount));
        publishFlow(data.flowLitersPerMinute);

        // System metrics
        haPtr->publishState("uptime", (float)(millis() / 1000));

        // WiFi signal if connected
        auto* wifiComp = domotics->getWiFi();
        if (wifiComp && wifiComp->isSTAConnected()) {
            int32_t rssi = wifiComp->getRSSI();
            haPtr->publishState("wifi_signal", (float)rssi);
        }

        DLOG_D(LOG_APP, "📡 Published to HA: Total=%.3f m³, Daily=%.3f m³, Yearly=%.3f m³, Flow=%.1f L/min",
               data.totalM3, data.dailyM3, data.yearlyM3, data.flowLitersPerMinute);
    } else if (flowPublishTimer.isReady() && haPtr && haPtr->isMQTTConnected() && waterMeter) {
        // Between two full publishes: the flow alone, when its figure changed
        const float flow = waterMeter->getData().flowLitersPerMinute;
        if (flowTenths(flow) != lastPublishedFlowTenths) {
            publishFlow(flow);
        }
    }
}
