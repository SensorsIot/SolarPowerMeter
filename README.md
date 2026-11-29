# ☀️ SolarPowerMeter

**See what your solar panel is producing, one MQTT message every five seconds.**

SolarPowerMeter pairs a Waveshare ESP32-C3-Zero with an INA226 to measure DC voltage, current, and instantaneous power. The meter is designed to send all three readings to an MQTT broker on your local network.

> 🚧 **Project status:** The functional specification is available. The repository currently contains an ESP-IDF starter app. Measurement, setup, and MQTT telemetry are planned for the first firmware release.

## 🔌 From panel to broker

```text
Solar DC bus + shunt  →  INA226  →  ESP32-C3-Zero  →  Wi-Fi  →  MQTT broker
```

| 🔧 Hardware | 📋 Design |
| --- | --- |
| Controller | Waveshare ESP32-C3-Zero |
| Sensor | INA226 with default I²C address `0x40` |
| I²C signals | SDA on GPIO4, SCL on GPIO3 |
| External shunt | 50 A / 75 mV, nominally 1.5 mΩ |
| Setup button | Onboard BOOT button (GPIO9) |

## 📡 Live telemetry

The meter will publish one JSON object containing volts, amps, and watts from the same measurement cycle.

**Default topic** `solar-power-meter/telemetry`

```json
{
  "voltage_v": 27.1,
  "current_a": 12.4,
  "power_w": 336.04
}
```

The LAN broker defaults to port `1883`. Telemetry uses QoS 0 with retain disabled. After a Wi-Fi or broker outage, the meter will reconnect and resume with fresh readings.

## 📲 Setup and calibration

1. On first boot, join the meter’s open setup Wi-Fi network and open the captive portal.
2. Enter Wi-Fi and MQTT credentials, the broker address and port, and the telemetry topic. Voltage and current gains are editable on the same screen and each defaults to `1.0`.
3. Save the settings. The portal will check both connections before saving. If a check fails, the portal stays open and identifies the failed connection.

To change settings later, hold **BOOT for three seconds while the meter is running**.

## 🛠️ Development

The first release targets ESP32-C3 with ESP-IDF and GitHub Actions. The functional specification defines the operating states, configuration fields, and verification criteria.

- 📘 [Functional specification](docs/SolarPowerMeter.md)
- ⚙️ [GitHub Actions build workflow](.github/workflows/build.yml)
