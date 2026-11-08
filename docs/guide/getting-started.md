# Getting Started

## Hardware Requirements

1.  **ESP32 Board**: ESP32-S3 or ESP32-C6 recommended (ESP32-S2 and original ESP32 are experimental) with at least 4 MB Flash.
2.  **DALI Physical Interface & Bus Power Supply**: The ESP32 uses 3.3V logic, whereas the DALI bus operates at ~16V DC (up to 250 mA). You need a DALI transceiver circuit (optocouplers/transistors) and a DALI bus power supply.
    *   **Default GPIO Pins**:
        *   `ESP32-S3` / `ESP32-S2` / `ESP32`: RX = `GPIO 14`, TX = `GPIO 17` (or `GPIO 16` / `GPIO 17` in base Kconfig).
        *   `ESP32-C6`: RX = `GPIO 5`, TX = `GPIO 14`.
    *   *Note:* RX and TX GPIO pins can be changed at any time in the WebUI (**Settings** -> **DALI Bus**) or at compile time via `menuconfig`.
3.  **Network Interface**:
    *   **Wi-Fi** (2.4 GHz STA + Provisioning AP) — default.
    *   **Ethernet** — W5500 (SPI) on ESP32-S3/C6/S2/ESP32, or Internal RMII (LAN8720 / IP101) on ESP32.

## Flashing & First Boot

### Option A: Pre-built Release Binary
1.  Download and unpack the latest firmware archive for your chip from [GitHub Releases](https://github.com/alice-trade/dali2mqtt/releases).
2.  Flash the firmware to your board using the included flash script or `esptool.py`.

### Option B: Build from Source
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

Log in with the default WebUI credentials:
*   **Username:** `admin`
*   **Password:** `dalimqttbrg12321` (in `Release` builds) or `admin` (in `Debug` builds)

Complete the initial setup across the settings tabs:
1.  **WiFi**: Enter your 2.4 GHz Wi-Fi SSID and Password.
2.  **MQTT**: Enter your Broker URI (e.g., `mqtt://192.168.1.10:1883` or `mqtts://broker:8883`), optional Username/Password, TLS CA certificate (if using custom TLS), and Base Topic (default: `dali_bridge`).
3.  **DALI Bus**: Verify that Driver 1 is enabled and the RX/TX GPIO pins match your hardware transceiver.
4.  **System**: Verify the mDNS domain (`dalimqtt`), Client ID, and update the WebUI password if desired.
5.  Click **Save and Complete Setup**. The device will store the settings in NVS and reboot.

## Normal Operation

After rebooting, the bridge connects to your Wi-Fi or Ethernet network and establishes an MQTT connection:
*   **WebUI:** Accessible at `http://<device-ip>/` or via mDNS at `http://dalimqtt.local` (or your custom `http_domain`).
*   **Initial Bus Sync:** Shortly after startup, the bridge schedules a staggered broadcast sync to poll registered DALI devices and publish their states and Home Assistant Discovery payloads.

### Factory Reset
Hold the BOOT Button (`GPIO 0`) for 5 seconds to perform a full factory reset. This erases the system configuration, custom device names, and the DALI device registry from NVS, and reboots the device back into Provisioning Mode.