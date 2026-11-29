# SolarPowerMeter — Functional Specification Document

**Revision:** 0.1 · **Status:** Draft for review · **Target:** First firmware release

## 1. System overview

SolarPowerMeter measures the output of a solar panel and publishes voltage, current, and instantaneous power to an MQTT broker on the local network. The operator configures network settings from the temporary setup Wi-Fi network and can view readings and edit calibration from the meter’s LAN address during normal operation.

The first release covers measurement, live telemetry, setup, editable field calibration, and automatic connection recovery. Accumulated energy is outside this release.

## 2. System architecture

| Layer | Responsibility |
| --- | --- |
| L2 — Application | Convert sensor readings to engineering units, manage operating modes, and schedule telemetry. |
| L1 — Interfaces | Expose captive setup to the operator and publish JSON telemetry to the LAN broker. |
| L0 — Foundation | Read the INA226 over hardware I²C, detect the BOOT button, persist settings, and establish network connections. |

The INA226 measures the DC bus and the voltage drop across an external shunt. The Waveshare ESP32-C3-Zero converts the readings and sends them over Wi-Fi. The reference installation is approximately 27 V and uses a 50 A / 75 mV shunt with a nominal resistance of 1.5 mΩ.

![SolarPowerMeter wiring diagram showing the chargers, battery, external shunt, INA226, and ESP32-C3](download.svg)

Two FreeRTOS tasks handle telemetry. The measurement task owns the INA226 and samples on the five-second schedule. It writes the complete, calibrated sample to a one-slot queue, replacing any sample still waiting there. The publishing task waits for that queue and sends samples from the active MQTT connection. A connection change invalidates any sample still waiting from the previous connection.

## 3. Implementation phases

| Phase | Entry | Exit criterion |
| --- | --- | --- |
| 1. Platform and measurement | Existing ESP-IDF project | GitHub Actions produces ESP32-C3 firmware, and the target reads an INA226 with a controlled input. |
| 2. Setup and connectivity | Runnable ESP32-C3 firmware | The operator can set Wi-Fi and MQTT settings, reuse them after restart, and reopen setup using BOOT. |
| 3. Telemetry and recovery | Measurement and configuration work on the target | A LAN subscriber observes the defined payload and cadence. Sensor, Wi-Fi, and broker fault scenarios satisfy the contracts below. |

## 4. Assumptions and open requirements

- The operator supplies a reachable LAN broker and valid credentials.
- The maximum installation voltage, measurement acceptance tolerance, and electrical bench setup remain to be confirmed. The nominal 27 V describes an operating point.
- The button threshold tolerance and maximum reconnect latency remain pending.

In the following chapters, each identified requirement is approved and required. Its source is the project interview unless tagged **derived**. Each verification contract gives the stimulus, expected result, and a failure condition where applicable. Section 12 defines shared evidence and cleanup.

## Part A — Application logic (L2)

### 5. Measurement and publication

| ID | Requirement | Verification contract |
| --- | --- | --- |
| FR-MEAS-01 | The meter shall obtain bus voltage and shunt voltage from the INA226 for each telemetry measurement cycle. | **Target.** Apply a stable bus voltage and shunt drop. Observe a reading for both inputs in one cycle. An incomplete read fails the contract. |
| FR-MEAS-02 | Before applying calibration corrections, the meter shall calculate current from the measured shunt drop using the nominal 1.5 mΩ shunt resistance. | **Host.** Supply a 15 mV shunt drop. Expect a nominal current of 10 A before output rounding. |
| FR-MEAS-03 | The meter shall compute instantaneous power from the reported voltage multiplied by the reported current from the same cycle. **Derived.** | **Host.** Supply reported values of 27 V and 10 A in the same cycle. Expect 270 W. A value calculated using either input from an earlier cycle fails. |
| FR-MEAS-04 | The meter shall multiply the measured bus voltage by the saved voltage gain before applying the voltage offset. The gain defaults to `1.0`. | **Host.** With a measured bus voltage of 25 V, expect 25 V at the default gain and 27 V at gain `1.08`, before output rounding. |
| FR-MEAS-05 | The meter shall multiply the nominal current by the saved current gain before applying the current offset. The gain defaults to `1.0`. | **Host.** With a nominal current of 10 A, expect 10 A at the default gain and 9.5 A at gain `0.95`, before applying the offset and before output rounding. |
| FR-MEAS-06 | The meter shall add the saved voltage offset in volts and current offset in amperes after applying the respective gains. Each offset defaults to zero and accepts any finite signed decimal. | **Host.** Given 25 V and 10 A before correction, gains of 1.08 and 0.95, and offsets of +0.2 V and −0.1 A, expect 27.2 V, 9.4 A, and 255.68 W. Load settings saved by the gain-only firmware and verify existing gains and network settings remain and both offsets are zero. |
| FR-PUB-01 | In normal operation with a working sensor and MQTT connection, the meter shall schedule one telemetry publish every five seconds. | **Bench.** With stable input and a connected subscriber, verify the five-second firmware schedule and capture successive arrivals to confirm regular publication. Individual arrival intervals have no strict tolerance. |
| FR-PUB-02 | The meter shall skip telemetry for any cycle in which the INA226 read fails. | **Bench.** Induce a sensor read failure with MQTT connected. Observe a gap for the affected interval. A zero, partial, or reused reading for that interval fails. |
| FR-PUB-03 | The meter shall retry a failed INA226 read at the next five-second interval. | **Bench.** Clear an induced sensor fault before the next scheduled interval. Observe a fresh read and valid telemetry at that interval. |
| FR-PUB-04 | The meter shall omit all telemetry generated during a network outage from subsequent publication. | **Bench.** Interrupt Wi-Fi or the broker, change the sensor input during the interruption, then restore connectivity. Observe fresh telemetry from the restored connection. Replay of outage readings fails. |

### 6. Operating states

| From | Event and guard | To | Required action or timing |
| --- | --- | --- | --- |
| Boot | No saved credentials | Setup | Start the captive portal (FR-SET-01). |
| Boot | Saved settings available | Connecting | Apply the saved settings (FR-CFG-02). |
| Connecting | Wi-Fi and MQTT ready | Online | Publish fresh readings on the five-second cadence (FR-PUB-01 and FR-PUB-04). |
| Online | Either connection is lost | Connecting | Reconnect automatically (FR-NET-01). |
| Online | INA226 read fails | Online | Skip, log, and retry the measurement (FR-PUB-02, FR-LOG-01, FR-PUB-03). |
| Connecting or Online | GPIO9 held for three seconds while firmware runs | Setup | Switch directly to the captive portal (FR-SET-02). |
| Setup | Settings submitted with valid calibration values | Validating setup | Keep the portal available while trying candidate settings (FR-SET-04). |
| Setup | Settings submitted with an invalid calibration value | Setup | Show a field error and preserve saved settings (FR-CFG-05 and FR-CFG-06). |
| Validating setup | Candidate Wi-Fi and MQTT connect and settings are saved | Setup complete | Show explicit success in the captive portal (FR-CFG-03 and FR-SET-05). |
| Setup complete | Confirmation display period ends | Online | Close setup and start publishing (FR-SET-05 and FR-PUB-01). |
| Validating setup | Candidate connection fails or reaches its deadline | Setup | Show the failing connection and preserve saved settings (FR-SET-06 through FR-SET-09, FR-CFG-03). |

A GPIO9 hold while Setup or Validating setup is active requires no mode change. Any hardware reset returns the board to Boot when GPIO9 is released. Holding GPIO9 low across reset can enter the ESP32-C3 ROM bootloader.

## Part B — Interfaces (L1)

### 7. Captive portal

| ID | Requirement | Verification contract |
| --- | --- | --- |
| FR-SET-01 | The meter shall open a Wi-Fi captive portal on startup when credentials are absent. | **Bench.** Start with erased settings. Join the setup Wi-Fi and observe the configuration form. Requiring previously configured Wi-Fi would fail. |
| FR-SET-02 | Holding GPIO9 for three seconds while the firmware is running shall switch the meter directly into Setup. | **Target.** Hold BOOT during operation, repeating with Wi-Fi and MQTT disconnected. The setup network and form become available without a hardware reset. Timing tolerance is pending in §4. |
| FR-SET-03 | The captive portal shall accept the configuration fields listed in §10. | **Bench.** Open the form and enter values for all listed fields. Each field is available for entry. |
| FR-SET-04 | The meter shall keep the captive portal available while testing candidate Wi-Fi and MQTT settings. | **Bench.** Submit settings with the broker response delayed. Confirm the setup network and portal remain available while validation is in progress. |
| FR-SET-05 | After both candidate connections succeed and the settings are saved, the meter shall show explicit success in the captive portal before closing the setup network. | **Bench.** Submit working settings. Observe the success message confirming the connections and save. Then observe the setup network close and telemetry arrive on the configured topic. |
| FR-SET-06 | If either candidate connection fails, the portal shall remain open and identify the failing connection. | **Bench.** Submit an invalid Wi-Fi password, then valid Wi-Fi with invalid broker credentials. In each case, observe that setup stays open and identifies Wi-Fi or MQTT respectively. |
| FR-SET-07 | The portal shall time out candidate Wi-Fi validation after at most 30 seconds from the start of the Wi-Fi attempt. | **Bench.** Submit settings for an unavailable network. Capture the attempt start and Wi-Fi timeout. The deadline is 30 seconds. |
| FR-SET-08 | After candidate Wi-Fi connects, the portal shall allow at most 15 seconds from the start of the candidate MQTT attempt for the broker connection. | **Bench.** Use valid Wi-Fi and a broker endpoint that does not respond. Capture the MQTT attempt start and timeout. The deadline is 15 seconds. |
| FR-SET-09 | The portal shall report an explicit connection failure when it receives it, without waiting for the validation deadline. | **Bench.** Use a broker that immediately rejects candidate credentials. Confirm the portal reports the rejection before the MQTT timeout. |

### 8. MQTT and LAN interfaces

| ID | Requirement | Verification contract |
| --- | --- | --- |
| FR-MQTT-01 | Each telemetry message shall be one JSON object with numeric `voltage_v`, `current_a`, and `power_w` from a single measurement cycle. | **Bench.** Subscribe and parse a message with a controlled sensor input. Observe all three numeric fields in the same object. Strings and values split across messages fail. |
| FR-MQTT-02 | The meter shall publish on the configured topic, with `solar-power-meter/telemetry` as the default. | **Bench.** Observe telemetry on the default topic, then save a different topic in the portal and observe subsequent telemetry on the new topic. Continued publication on the old topic fails. |
| FR-MQTT-03 | The meter shall connect to the configured LAN broker using MQTT over TCP without TLS. | **Bench.** Configure a broker that accepts plain MQTT and observe a successful MQTT session over TCP. |
| FR-MQTT-04 | The meter shall connect on port `1883` by default and use the port entered in the captive portal when specified. | **Bench.** Validate settings with the port left blank against a broker on `1883`. Then configure a different listening port, save, and restart. Observe a successful broker connection on the saved port. |
| FR-MQTT-05 | The meter shall publish telemetry with QoS 0. | **Bench.** Inspect an outbound telemetry PUBLISH packet and verify that its QoS bits indicate 0. |
| FR-MQTT-06 | The meter shall publish telemetry with the retain flag cleared. | **Bench.** Inspect an outbound telemetry PUBLISH packet and verify that its retain flag is clear. On a clean topic, a new subscriber receives its first reading at the next live publication. |

```json
{"voltage_v": 27.1, "current_a": 12.4, "power_w": 336.04}
```

| ID | Requirement | Verification contract |
| --- | --- | --- |
| FR-WEB-01 | The meter shall serve a browser page at its LAN address that shows the latest successful voltage, current, and power reading and its age. | **Bench.** Open the meter’s LAN address and vary the sensor input. Observe that the values refresh without reloading the page and continue to update when the MQTT broker is unavailable. |
| FR-WEB-02 | The LAN page shall let the operator edit and save the same voltage and current gains and offsets used by the setup portal. | **Bench.** Open the meter’s LAN page, save valid calibration values, and verify the next measurement uses them. Restart and confirm all four values persist. Submit an invalid value and confirm the saved calibration is preserved. |

## Part C — Foundation and transport (L0)

### 9. Hardware and network

| ID | Requirement | Verification contract |
| --- | --- | --- |
| CON-HW-01 | The meter shall use ESP-IDF hardware I²C with GPIO4 as SDA and GPIO3 as SCL on the Waveshare ESP32-C3-Zero. | **Target.** Attach the sensor on those pins and observe successful INA226 reads and I²C traffic on the assigned lines. |
| CON-HW-02 | The firmware shall use the 7-bit I²C address `0x40` for the INA226 by default. | **Target.** Attach the intended module to the specified I²C pins. Capture a register read at address `0x40` and confirm the module acknowledges it and returns an INA226 register value. |
| FR-NET-01 | The meter shall automatically restore Wi-Fi and MQTT connections when the configured services become available after an outage. | **Bench.** Interrupt and restore Wi-Fi and MQTT separately. Observe a new broker connection and fresh telemetry without operator action. Maximum recovery time is pending in §4. |

## Part D — Cross-cutting concerns

### 10. Configuration and security

| Setting | Purpose | Default |
| --- | --- | --- |
| Wi-Fi network name and password | Join the operator's LAN | Entered during setup |
| MQTT broker address | Locate the broker on the LAN | Entered during setup |
| MQTT broker port | Select the broker's TCP listening port | `1883` |
| MQTT username and password | Authenticate to the broker | Entered during setup |
| MQTT topic | Select the telemetry topic | `solar-power-meter/telemetry` |
| Voltage gain | Multiply the measured bus voltage by this dimensionless factor. Accept finite decimals greater than zero. | `1.0` |
| Current gain | Multiply the nominal current by this dimensionless factor. Accept finite decimals greater than zero. | `1.0` |
| Voltage offset | Add a signed offset in volts after applying the voltage gain | `0.0` |
| Current offset | Add a signed offset in amperes after applying the current gain | `0.0` |

The agreed security profile is a local broker and a temporary open setup network with no portal login.

| ID | Requirement | Verification contract |
| --- | --- | --- |
| FR-CFG-01 | The meter shall retain the active settings when Setup is opened before replacements are submitted. | **Target.** Save working settings, reopen Setup, then power-cycle without submitting. The original settings remain usable. |
| FR-CFG-02 | The meter shall persist saved settings and reuse them on restart. | **Bench.** Save a working configuration, remove power, then restore it. Observe reconnection using the saved network, broker credentials, and topic without repeating setup. |
| FR-CFG-03 | The meter shall save submitted settings only after connecting to both Wi-Fi and MQTT with those settings. | **Bench.** Begin with saved working settings. Submit a candidate that fails at Wi-Fi, then one that fails at MQTT. Restart after each attempt and confirm the prior settings still work. Submit a working candidate with a different topic, restart, and confirm it is now used. |
| FR-CFG-04 | The meter shall let the operator edit and save both gains and both offsets on the same captive portal form as Wi-Fi and MQTT settings. | **Bench.** Edit all calibration values on the configuration form and save with working network settings. With steady sensor input, observe that telemetry reflects the calibration. Restart and verify that telemetry still reflects them and all saved calibration values are available for editing. |
| FR-CFG-05 | The captive portal shall accept only finite decimal gains greater than zero and finite signed offsets and identify invalid fields on submission. | **Bench.** Submit a positive decimal in both fields and verify validation proceeds. For each field, submit zero, a negative value, nonnumeric text, and a non-finite value. Verify the portal stays open and marks the invalid field. |
| FR-CFG-06 | The meter shall preserve the saved configuration if any submitted calibration value is invalid. | **Bench.** Start with a saved working configuration. Submit an invalid gain along with a different MQTT topic. Restart and verify the previous gains and topic are still in use. |
| FR-SEC-01 | The setup access point shall allow association without a Wi-Fi password. | **Bench.** Start Setup and join the access point from a client with no saved setup credentials. A password prompt fails. |
| FR-SEC-02 | The captive portal shall allow access to the configuration form without a portal login. | **Bench.** Open the form from a newly joined client. A portal login prompt fails. |

### 11. Logging and build

| ID | Requirement | Verification contract |
| --- | --- | --- |
| FR-LOG-01 | The firmware shall log INA226 read failures. | **Target.** Induce an INA226 read failure. Capture a log entry identifying the read failure during the affected measurement cycle. |
| CON-BUILD-01 | GitHub Actions shall build the firmware for the ESP32-C3 using ESP-IDF. | **CI.** Dispatch the firmware build and examine the build log and output. The selected target is `esp32c3` and the workflow produces firmware successfully. |

## Part E — Operation and verification

### 12. Acceptance and evidence

First-time setup starts with a fresh device and a reachable test broker. The operator joins the setup Wi-Fi, opens the form, and enters LAN and broker settings. During normal operation an MQTT subscriber observes telemetry. For reconfiguration, the operator holds BOOT for three seconds after the device has started.

Host verification records the inputs and computed results. Target verification captures firmware logs and I²C observations. Bench verification captures portal behavior, timestamped MQTT messages, and connection events as relevant to each contract. CI evidence is the build log and firmware artifact. After each fault scenario, restore working network access and sensor input. Reset saved settings between first-boot scenarios. Record timing and measurement observations against the agreed tolerances once those values are defined.
