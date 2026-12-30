# Getting Started

## Hardware Requirements

1.  **ESP32 Board**: ESP32-S3 or ESP32-C6 recommended (ESP32 is experimental) with at least 4 MB Flash.
2.  **DALI Physical Interface & Bus Power Supply**: The ESP32 uses 3.3V logic, whereas the DALI bus operates at ~16V DC (up to 250 mA). You need a DALI transceiver circuit (optocouplers/transistors) and a DALI bus power supply.
    *   **Default GPIO Pins**:
        *   `ESP32-S3` / `ESP32`: RX = `GPIO 14`, TX = `GPIO 17` (or `GPIO 16` / `GPIO 17` in base Kconfig).
        *   `ESP32-C6`: RX = `GPIO 5`, TX = `GPIO 14`.
    *   **Signal Polarity (`invert_rx` / `invert_tx`)**:
        *   `Invert RX` *(enabled by default)*: Expects active-low RX logic (16 V bus idle = `HIGH` on ESP GPIO, 0 V bus active = `LOW`). Disable if your optocoupler circuit pulls the ESP RX pin `LOW` when the 16 V bus is idle.
        *   `Invert TX` *(disabled by default)*: Drives `HIGH` on ESP GPIO to pull the DALI bus active (`LOW`). Enable for active-low TX transceivers/shields.
    *   *Note:* RX/TX GPIO pins and signal polarity can be configured during initial setup, at any time in the WebUI (**Settings** -> **DALI Bus**), or at compile time via `menuconfig`.
3.  **Network Interface**:
    *   **Wi-Fi** (2.4 GHz STA + Provisioning AP) — default.
    *   **Ethernet** — W5500 (SPI) on ESP32-S3/C6/ESP32, or Internal RMII (LAN8720 / IP101) on ESP32.

## Flashing & First Boot

### Option A: Web Flasher (Recommended)
1.  Connect your ESP32 board via USB and open the **[Web Flasher](/flasher)** in Chrome, Edge, or Opera.
2.  Select **Wi-Fi** or **Ethernet**, click **Connect & Flash**, and follow the browser prompts.

### Option B: Pre-built Release Binary
1.  Download and unpack the latest firmware archive for your chip from [GitHub Releases](https://github.com/alice-trade/dali2mqtt/releases).
2.  Flash the firmware to your board using the included flash script or `esptool.py`.

### Option C: Build from Source
```bash
# 1. Optional: automatically fetch ESP-IDF and toolchains
python3 bootstrap.py -t esp32s3,esp32c6

# 2. Build and flash using the helper script (Linux/macOS: ./build.sh, Windows: .\build.ps1)
./build.sh flash -t esp32s3 -b Release
```

---

## Provisioning Mode (First Boot)

On first boot (when Wi-Fi credentials are not yet configured), the bridge starts a Wi-Fi Access Point:

*   **SSID:** `DALI-MQTT-Bridge`
*   **Password:** `bridge123` (or as configured in `CONFIG_DALI2MQTT_WIFI_AP_PASS`)
*   **WebUI Address:** `http://192.168.4.1` or `http://dalimqtt.local`

Sign in with the default WebUI credentials:
*   **Username:** `admin`
*   **Password:** `dalimqttbrg12321` (in `Release` builds) or `admin` (in `Debug` builds)

Complete the initial setup wizard:
1.  **Wi-Fi** *(skipped on Ethernet builds)*: Enter your 2.4 GHz Wi-Fi SSID and Password, then click **Continue**.
2.  **MQTT**: Enter your Broker URI (e.g., `mqtt://192.168.1.10:1883` or `mqtts://broker:8883`), optional Username/Password, Base Topic (default: `dali_bridge`), and Home Assistant Discovery toggle (expand **Advanced** for Client ID or TLS CA certificate), then click **Continue**.
3.  **DALI & System**: Verify DALI RX/TX GPIO pins and signal polarity (`Invert RX` / `Invert TX`), mDNS domain (`dalimqtt`), and WebUI / REST API credentials.
4.  Click **Save & Connect**. The device will store the settings in NVS and reboot.

## Normal Operation

After rebooting, the bridge connects to your Wi-Fi or Ethernet network and establishes an MQTT connection:
*   **WebUI:** Accessible at `http://<device-ip>/` or via mDNS at `http://dalimqtt.local` (or your custom `http_domain`).
*   **Initial Bus Sync:** Shortly after startup, the bridge schedules a staggered broadcast sync to poll registered DALI devices and publish their states and Home Assistant Discovery payloads.

### Factory Reset
Hold the BOOT / Reset Button (`GPIO 0` on ESP32 / ESP32-S3, or `GPIO 9` on ESP32-C6 with Wi-Fi setup) for 5 seconds to perform a full factory reset. This erases the system configuration, custom device names, and the DALI device registry from NVS, and reboots the device back into Provisioning Mode.