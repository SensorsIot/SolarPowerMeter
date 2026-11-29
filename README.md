# ☀️ SolarPowerMeter

**Live solar voltage, current, and power over MQTT.**

SolarPowerMeter uses a Waveshare ESP32-C3-Zero and an INA226 to measure a solar DC circuit. Every five seconds it sends one reading to your local MQTT broker. Configure Wi-Fi, MQTT, and calibration from a browser.

## 🔌 Hardware

![SolarPowerMeter wiring diagram showing the chargers, battery, external shunt, INA226, and ESP32-C3](docs/download.svg)

| Component | Connection |
| --- | --- |
| Waveshare ESP32-C3-Zero | USB for power and flashing during setup |
| INA226 | SDA → GPIO4, SCL → GPIO3, common logic ground, I²C address `0x40` |
| External shunt | 50 A / 75 mV, nominally 1.5 mΩ |

The table gives the digital connections. Use the INA226 module documentation for its supply, voltage-sense, and shunt connections. Bench-test the meter with a controlled DC source before connecting it to the solar installation.

## 📲 Set up the meter

1. On first boot, join **SolarPowerMeter Setup**. Open the captive portal or navigate to `http://192.168.20.1/`.
2. Enter your Wi-Fi network and broker details. The MQTT port defaults to `1883`, and the topic defaults to `solar-power-meter/telemetry`.
3. Select **Test and save**. The meter checks both connections before saving. Wait for **Setup successful**, then reconnect to your normal Wi-Fi when the setup network closes. If a check fails, the portal stays open and identifies the failed connection.
4. Hold **BOOT** for three seconds while the meter is running to reopen setup. Re-enter the Wi-Fi and MQTT passwords when saving changes.

For calibration, compare the reported readings with your reference meter and adjust the voltage and current gains and offsets. Gains start at `1.0` and offsets at `0.0`. The meter applies each correction as `measured × gain + offset`. Power is calculated from the corrected voltage and current.

## 📡 Read measurements

Open the meter’s LAN address in your browser to see the latest voltage, current, and power. The USB serial log shows the LAN address when Wi-Fi connects. Use the page’s **Calibration** form to change the gains and offsets during normal operation. Changes are saved across restarts.

Look for `solarpowermeter` in the router’s DHCP client list or `SOLARPOWERMETER` in a network scanner that reads NetBIOS names.

Subscribe to `solar-power-meter/telemetry` on your broker, or to the topic you chose in setup. Each message contains volts, amps, and watts from one measurement cycle.

```json
{
  "voltage_v": 27.1,
  "current_a": 12.4,
  "power_w": 336.04
}
```

## 🛠️ Build and flash

**GitHub Actions.** Run **Build firmware** from the Actions tab. Download the `SolarPowerMeter-esp32c3` artifact from the successful run. It includes the firmware, flash images, and `flash/flash_args` with the image offsets.

**Local build.** With ESP-IDF **v6.0.2** activated, run from the repository root:

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Use your board’s USB serial device in place of `/dev/ttyACM0` if it differs.
To monitor an already-flashed meter, run `idf.py -p /dev/ttyACM0 monitor`. The serial console shows sensor identification, voltage, current, power, and errors.

## 📚 References

- [SolarPowerMeter functional specification](docs/SolarPowerMeter.md)
- [Waveshare ESP32-C3-Zero pinout](https://mischianti.org/waveshare-esp32-c3-zero-high-resolution-pinout-datasheet-and-specs/#pins)
- [Texas Instruments INA226 datasheet](https://www.ti.com/lit/ds/symlink/ina226.pdf)
- [GitHub Actions workflow](.github/workflows/build.yml)
