# DALI-to-MQTT Bridge for ESP

A bridge between the DALI bus and MQTT for the ESP32 platform. This project allows you to integrate DALI lighting systems into smart home ecosystems such as Home Assistant, Node-RED, and others.

## Architecture

The **dali2mqtt** firmware runs on ESP32-S3, ESP32-C6, or ESP32 over Wi-Fi or Ethernet (W5500 SPI / LAN8720 RMII), acting as a bidirectional gateway between a physical DALI bus transceiver and an MQTT broker.


```mermaid
graph LR
    HA[Home Assistant] <--> MQTT((MQTT Broker))
    JS[Other Service] <--> MQTT
    MQTT <--> ESP[ESP32 DaliMQTT]
    ESP <--> DALI[DALI Bus]
    DALI <--> L1((Light 1))
    DALI <--> L2((Light 2))
    DALI <--> S1((Switch))
```

## Capabilities

*   **DALI Control**: Send brightness commands (DAPC), ON/OFF, DT8 color commands (CCT & RGB/RGBWAF), and Scene recall commands to individual devices (short/long address) and groups.
*   **Two-Way Communication**: Poll luminaire status (brightness level, lamp status) and publish this data to MQTT.
*   **Passive Monitoring**: The bridge constantly "listens" to the DALI bus. If a command is sent from another controller (e.g., a wall-mounted DALI controller), the bridge detects this change and sends the updated state to MQTT, ensuring full synchronization.
*   **DALI Bus Management**:
    *   **Automatic Addressing (Commissioning)**: Launch the initialization process to discover new devices on the bus and automatically assign them short addresses.
    *   **Bus Scanning**: Ability to scan for all active, already addressed devices at any time.
*   **Web UI**: Built-in web server for easy WiFi/MQTT setup, as well as DALI bus management (scanning, initialization, groups, scenes).
*   **Home Assistant Auto-Discovery**: Option which automatically publishes configuration messages to integrate DALI lights and groups into Home Assistant without manual configuration.

## Hardware Requirements

1.  **ESP-based Board**: Any board with an ESP32-S3, ESP32-C6 (ESP32 is experimental) module (e.g., ESP32-S3-DevKitC) with Wifi module.
2.  **DALI Transceiver/Power Supply**: A specialized circuit/device that provides DALI bus power and converts ESP32 logic levels to DALI electrical signals.

## Software Requirements

1.  **ESP-IDF** (v5.4+ or v6.x): Can be installed automatically using `./bootstrap.py` or via the [official ESP-IDF guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/index.html).
2.  **GCC** (xtensa/riscv-esp-elf-g++): The C/C++ compiler provided by ESP-IDF.
3.  **Git**: To clone the repository and fetching dependencies.
4.  **CMake**: Build system. Ninja or GMake also required
5.  **Python 3**: Required by ESP-IDF also for pytest suites.
6.  **Node.js and npm**: To build the Web UI frontend.

## Building and Flashing

### 1. Clone the Repository

```bash
git clone <YOUR_REPO_URL>
cd daliMQTT
```
**Optional:** automatically download ESP-IDF and install toolchains:
```bash
python3 bootstrap.py -t esp32,esp32s3,esp32c6
```
### 2. Project Configuration

All main settings are exposed in `menuconfig`. You can change DALI pins, default parameters, and other options.

Using build.sh bash script:
```bash
# build.sh will try to find esp-idf export.sh but you may need to source it
# Run menuconfig
./build.sh menuconfig
```
Or manually:
```bash
# Activate ESP-IDF environment
. $HOME/esp/esp-idf/export.sh

# Configure project for Release
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=/path/to/esp-idf/tools/cmake/toolchain-esp<chip>.cmake -GNinja .

# Run menuconfig
cmake --build build --target menuconfig
```
Main settings are located under the `DALI MQTT Bridge Settings` section.

### 3. Build and Flash

The process consists of building and flashing the firmware.

```bash
# Build firmware
./build.sh app

# Flash
./build.sh flash

# Monitor
./build.sh monitor

# Or using cmake directly:
cmake --build build
cmake --build build --target flash
```

Available CMake feature flags:
*   `-DENABLE_ETHERNET=ON` — Compile for Ethernet instead of Wi-Fi.
*   `-DDISABLE_WEBUI=ON` — Disable built-in Web UI and HTTP server.
*   `-DDISABLE_HASS_DISCOVERY=ON` — Disable Home Assistant discovery by default.
*   `-DENABLE_LTO=ON` — Enable Link-Time Optimization (ESP-IDF >= 6.0).

## Initial Setup (Provisioning)

On the first boot, the device does not have credentials to connect to your network. It will enter provisioning mode:

1.  **Connect to Wi-Fi AP**: SSID `DALI-MQTT-Bridge`, password `bridge123` (configurable in `menuconfig`).
2.  **Open Web UI**: Navigate to `http://192.168.4.1` or `http://dalimqtt.local`.
3.  **Sign in**:
    *   **Username**: `admin`
    *   **Password**: `dalimqttbrg12321` (Release builds) or `admin` (Debug builds / default Kconfig).
4.  **Complete the Setup Wizard**:
    *   **Wi-Fi** *(skipped on Ethernet)*: Enter your 2.4 GHz network SSID and password.
    *   **MQTT**: Set Broker URI (e.g., `mqtt://192.168.1.10:1883` or `mqtts://broker:8883`), optional credentials, Base Topic (default `dali_bridge`), and Home Assistant Discovery (expand **Advanced** for Client ID or TLS CA certificate).
    *   **DALI & System**: Verify DALI RX/TX GPIO pins and signal polarity (`Invert RX` / `Invert TX`), mDNS domain, and Web UI / REST API credentials.
5.  **Save**: Click **Save & Connect**. The bridge will save the configuration to NVS and reboot into normal operation.

## DALI Bus Setup

Once the device connects to your network, you can manage the bus from the Web UI:

1.  **Overview Tab**: View Network, MQTT, DALI bus health/device counts, faults, and system metrics.
2.  **Devices Tab**:
    *   **Scan**: Scans all 64 short addresses for already addressed luminaires and 24-bit input devices without altering addresses.
    *   **Commission**: Assigns free short addresses (`0`–`63`) to unaddressed **Luminaires (Gear)** or **Input Devices**.
    *   **Control & Naming**: Filter/search devices, rename inline (used in Home Assistant Discovery), blink to identify, toggle ON/OFF, dim (`0`–`254`), and inspect GTIN / min / max / failure levels.
3.  **Groups & Scenes Tab**:
    *   **Groups**: Edit memberships **By Group** (with live group ON/OFF and brightness test) or **By Device** (matrix `0`–`15`), and sync memberships from ballasts.
    *   **Scenes**: Configure and save brightness levels (or `MASK` / `255` to exclude) for Scenes `0`–`15` directly into ballast memory.

## MQTT API

After successful configuration, the bridge will start interacting with the MQTT broker.

### Light Control (Command Topic)

Supported command topics (`{base_topic}` defaults to `dali_bridge`):

*   `{base_topic}/light/{long_address}/set` — device by 24-bit HEX address (e.g., `0A1B2C`).
*   `{base_topic}/light/bus/{bus_id}/short/{short_addr}/set` — device by short address (`0`–`63`).
*   `{base_topic}/light/bus/{bus_id}/group/{group_id}/set` — group (`0`–`15`).
*   `{base_topic}/light/broadcast/set` — broadcast to all devices on the bus.

**Payload Example (JSON):**

```json
{
  "state": "ON",
  "brightness": 254,
  "color_temp": 250,
  "color": { "r": 254, "g": 128, "b": 0, "w": 200 }
}
```

*   `state`: `"ON"` or `"OFF"`.
*   `brightness`: `0`–`254`.
*   `color_temp` *(optional, DT8)*: Color temperature in mireds (`153`–`500`).
*   `color` *(optional, DT8)*: RGB (`r`, `g`, `b`) and optional `w`, `a`, `f` channels (`0`–`254`).

### Get State (State Topic)

The bridge polls devices and publishes state updates to:
*   `{base_topic}/light/{long_address}/state` — individual luminaire state.
*   `{base_topic}/light/{long_address}/attributes` — static metadata (`short_address`, `bus`, `device_type`, `gtin`, min/max/power-on/failure levels).
*   `{base_topic}/light/bus/{bus_id}/group/{group_id}/state` — group state.

**Payload Example (JSON):**

```json
{
  "state": "ON",
  "brightness": 128,
  "status_byte": 4,
  "available": true,
  "lamp_failure": false,
  "gear_failure": false,
  "color_mode": "rgbw",
  "color": { "r": 254, "g": 128, "b": 0, "w": 200 }
}
```
*For DT8 luminaires and groups, `"color_mode"` (`"color_temp"`, `"rgb"`, or `"rgbw"`) is included along with `"color_temp"` (in mireds) or `"color"` (`r`, `g`, `b`, and `w` for `rgbw`).*

### Scene Control (Scene Command Topic)

Activate DALI scenes by sending a command to:
`{base_topic}/scene/bus/{bus_id}/set`

**Payload (Home Assistant):**
```
Scene 5
```

**Payload (JSON):**
```json
{
  "scene": 5
}
```
*   `scene`: Scene number from `0` to `15`.

### Group Management (Group Command Topic)

Add or remove a device from a group:
`{base_topic}/config/group/set`

**Payload Example (JSON):**

```json
{
  "long_address": "0A1B2C",
  "group": 3,
  "state": "add"
}
```
*   `long_address`: Device 24-bit HEX address (e.g. `0A1B2C`).
*   `group`: Group number (`0`–`15`).
*   `state`: `"add"` or `"remove"`.

The updated group mask is published to `{base_topic}/light/{long_address}/groups`.

### Control Device Events

24-bit event frames from DALI-2 control devices are published to:
*   `{base_topic}/event/long/{long_address}` (if mapped in registry)
*   `{base_topic}/event/short/{short_address}`
*   `{base_topic}/event/group/{device_group}` (device group addressing, `0`–`31`)
*   `{base_topic}/event/instance_group/{instance_group}` (instance group addressing, `0`–`31`)
*   `{base_topic}/event/instance/{instance_type}/{instance_number}` (instance addressing)

**Payload Example (JSON):**

```json
{
  "type": "event",
  "bus": 0,
  "address_type": "short",
  "address": 10,
  "instance": 1,
  "instance_type": 4,
  "event_code": 81,
  "illuminance_raw": 81
}
```
*Depending on `"address_type"`, the target identifier is reported in `"address"` (`long`/`short`), `"group"` (`group`), or `"instance_group"` (`instance_group`), and omitted for `instance`.*
*For occupancy sensors (`instance_type: 3`), boolean `"occupied"` and `"movement"` fields are included for valid Part 303 events; for light sensors (`instance_type: 4`), the 10-bit relative `"illuminance_raw"` value (`0`–`1023`) is included.*

### Availability & Diagnostics

*   `{base}/status` — Bridge availability (`online` / `offline` LWT).
*   `{base}/system/fault` — Bus physical health (`{"bus_fault":"none"}` or `{"bus_fault":"short_circuit_or_no_power"}`).
*   `{base}/system/stats` — Periodic bridge telemetry (`uptime_seconds`, `free_heap`, and DALI `bus_stats`).
*   `{base}/ip_addr`, `{base}/version`, `{base}/build_time` — Bridge metadata.
*   `{base}/config/get`, `{base}/config/set` — Read or update bridge configuration via JSON.
*   `{base}/config/bus/scan`, `{base}/config/bus/initialize`, `{base}/config/input_device/initialize` — Trigger non-destructive scan or commissioning (status reported on `{base}/config/bus/sync_status`).
*   `{base}/ota/update` — Trigger OTA firmware download from an HTTP/HTTPS URL (plain URL string or `{"url":"...","sha256":"..."}`; status reported on `{base}/ota/status`).

## Development and Testing

### Building Tests

To build the test firmware, pass the `BUILD_TESTING=ON` flag to the CMake command:

```bash
# Install pytest
pip install pytest pytest-embedded pytest-embedded-idf pytest-embedded-serial-esp

# Configuration for building tests
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=/path/to/esp-idf/tools/cmake/toolchain-esp<chip>.cmake

# Build and run unit tests
cmake --build build --target pytest-unit

# Build and run integration tests
cmake --build build --target pytest-integration
```
### Static Analysis

```bash
./build.sh lint -t esp32c6      # Runs clang-tidy
./build.sh cppcheck -t esp32c6  # Runs cppcheck
```

## Project Structure

```
.
├── docs/                 # Documentation site
├── integration/          # Pytest-embedded firmware integration tests
├── Kconfig/              # Project compile-time configuration
├── scripts/              # CMake scripts
├── support/              # ESP-IDF configuration for ESP chip targets
├── src/DaliMQTT/         # Firmware source code
│   ├── dali/             # RMT based transceiver
│   ├── mqtt/             # MQTT client, bridge router, and Home Assistant Discovery
│   ├── network/          # Network abstraction (Wi-Fi & Ethernet backends)
│   ├── system/           # Firmware coordination classes
│   ├── utils/            # Utilities
│   └── webui/            # Embedded Web Interface
└── tests/                # Unit test suite
```