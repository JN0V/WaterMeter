# WaterMeter v1.0.4 💧

Official public release of the ESP32 Water Meter monitor.

## Key Features 🚀
- **Anti-Bounce Logic**: Advanced "High-State Stability" algorithm eliminates double-counting on slow flows.
- **Home Assistant**: Native Energy Dashboard support (via MQTT auto-discovery).
- **Isolation**: MOSFET-based circuit design for interference-free operation.
- **Data Safety**: Auto-save to NVS and auto-recovery.
- **WebUI**: Modern configuration interface.

## Installation 📦
1. Flash the attached `firmware.bin` using ESPTool or PlatformIO.
2. Connect to WiFi AP `WaterMeter-ESP32-XXXX`.
3. Configure via `http://192.168.4.1`.

**Full Documentation**: [README.md](https://github.com/JN0V/WaterMeter/blob/v1.0.4/README.md)
