# HTTP API Reference

The bridge provides a REST HTTP API used by the built-in WebUI.

**Authentication:** All `/api/*` endpoints require HTTP **Basic Authentication** (`Authorization: Basic <base64(user:pass)>`).

---

## System & Status

### Get System Info
*   **GET** `/api/info`
*   **Description:** Returns hardware metrics, firmware version, network/MQTT status, current DALI bus operation state, and OTA update status.
*   **Response (`200 OK`):**
    ```json
    {
      "version": "0.16.0",
      "chip_model": "ESP32-S3",
      "chip_cores": 2,
      "firmware_verbosity_level": 2,
      "free_heap": 184320,
      "uptime_seconds": 3600,
      "ip": "192.168.1.50",
      "network_type": "Wi-Fi",
      "mqtt_status": "Connected",
      "net_status": "Connected",
      "dali_status": "Idle",
      "configured": true,
      "ota": {
        "installed_version": "0.16.0",
        "latest_version": "0.16.0",
        "update_available": false,
        "release_url": "",
        "is_updating": false,
        "is_checking": false,
        "status": "idle"
      }
    }
    ```

---

## Configuration

### Get Configuration
*   **GET** `/api/config`
*   **Description:** Returns the current configuration. Passwords and private certificates are omitted; boolean flags (`has_wifi_pass`, `has_mqtt_pass`, `has_http_pass`, `has_mqtt_ca_cert`) indicate whether secrets are stored.
*   **Response (`200 OK`):**
    ```json
    {
      "wifi_ssid": "MyHomeWiFi",
      "has_wifi_pass": true,
      "mqtt_uri": "mqtt://192.168.1.10:1883",
      "mqtt_user": "mqtt_user",
      "has_mqtt_pass": true,
      "mqtt_base_topic": "dali_bridge",
      "has_mqtt_ca_cert": false,
      "client_id": "dali_a1b2c3",
      "http_domain": "dalimqtt",
      "http_user": "admin",
      "has_http_pass": true,
      "dali_poll_interval_ms": 300000,
      "telemetry_interval_sec": 60,
      "ota_check_interval_days": 3,
      "ota_url": "https://api.github.com/repos/alice-trade/dali2mqtt/releases/latest",
      "hass_discovery_enabled": true,
      "hass_discovery_prefix": "homeassistant",
      "syslog_server": "",
      "syslog_enabled": false,
      "raw_monitor_enabled": false,
      "buses": [
        {
          "enabled": true,
          "rx_pin": 16,
          "tx_pin": 17
        }
      ]
    }
    ```

### Set Configuration
*   **POST** `/api/config`
*   **Payload:** JSON object with any subset of configuration fields (`wifi_ssid`, `wifi_password`, `mqtt_uri`, `mqtt_user`, `mqtt_pass`, `mqtt_base_topic`, `mqtt_ca_cert`, `client_id`, `http_domain`, `http_user`, `http_pass`, `dali_poll_interval_ms`, `telemetry_interval_sec`, `ota_check_interval_days`, `ota_url`, `hass_discovery_enabled`, `hass_discovery_prefix`, `syslog_enabled`, `syslog_server`, `raw_monitor_enabled`, `buses`).
*   **Response (`200 OK`):**
    ```json
    {
      "status": "ok",
      "reboot": false,
      "message": "Settings saved successfully."
    }
    ```
*   **Note:** Modifying network credentials, MQTT connection parameters, Client ID, OTA check interval, raw monitor mode, or DALI RX/TX GPIO pins automatically triggers a device reboot. Updating polling intervals or WebUI credentials applies immediately without rebooting.

---

## DALI Operations

### Get Devices
*   **GET** `/api/dali/devices`
*   **Description:** Streams a JSON array of all discovered DALI control gears (`type: "gear"`) and 24-bit input devices (`type: "input"`).
*   **Response (`200 OK`):**
    ```json
    [
      {
        "long_address": "0A1B2C",
        "driverId": 0,
        "short_address": 0,
        "available": true,
        "gtin": "040083219876",
        "type": "gear",
        "level": 254,
        "dt": 8,
        "lamp_failure": false,
        "min": 1,
        "max": 254,
        "on_level": 254,
        "fail_level": 254,
        "supports_tc": true,
        "supports_rgb": false
      },
      {
        "long_address": "FD0001",
        "driverId": 0,
        "short_address": 1,
        "available": true,
        "type": "input"
      }
    ]
    ```

### Control Device
*   **POST** `/api/dali/device/control`
*   **Description:** Directly sets the brightness level (`0`–`254`) or power state (`"ON"` / `"OFF"`) of a luminaire by its 24-bit Long Address.
*   **Payload:**
    ```json
    {
      "address": "0A1B2C",
      "level": 180,
      "state": "ON"
    }
    ```

### Get Bus Operation Status
*   **GET** `/api/dali/status`
*   **Response (`200 OK`):**
    ```json
    {
      "status": "idle"
    }
    ```
    Possible values: `"idle"`, `"scanning"`, `"initializing"`, `"refreshing_groups"`.

### Scan Bus
*   **POST** `/api/dali/scan`
*   **Response:** `202 Accepted` (or `409 Conflict` if another bus operation is running). Starts a non-destructive background scan of all 64 short addresses for both 16-bit luminaires and 24-bit input devices, followed by a group assignment refresh.

### Commission Luminaires (Control Gear)
*   **POST** `/api/dali/initialize`
*   **Response:** `202 Accepted` (or `409 Conflict`). Starts the DALI random address binary search commissioning sequence for unaddressed luminaires.

### Commission Input Devices
*   **POST** `/api/dali/initialize-cd`
*   **Response:** `202 Accepted` (or `409 Conflict`). Starts the DALI-2 24-bit commissioning sequence for unaddressed control devices.

### Device Custom Names
*   **GET** `/api/dali/names`
    *   Returns a JSON object mapping Long Address to custom name: `{"0A1B2C": "Kitchen Island", "FD0001": "Hallway PIR"}`.
*   **POST** `/api/dali/names`
    *   **Payload:** `{"0A1B2C": "Kitchen Island", "FD0001": "Hallway PIR"}`
    *   Saves friendly names to NVS.

### Group Management
*   **GET** `/api/dali/groups`
    *   Returns a JSON map of Long Address -> Array of Group IDs (`0`–`15`): `{"0A1B2C": [0, 1], "DDEEFF": [2]}`.
*   **POST** `/api/dali/groups`
    *   **Payload:** `{"0A1B2C": [0, 1], "DDEEFF": [2]}`
    *   Writes group membership changes directly to the DALI ballasts and updates the NVS cache.
*   **POST** `/api/dali/groups/refresh`
    *   Queries all short addresses on the DALI bus (`QueryGroups0_7` / `QueryGroups8_15`) in a background task to synchronize cached group memberships.

### Scene Management
*   **GET** `/api/dali/scenes?id=0`
    *   Returns configured levels (`0`–`254`, or omitted/`255` if masked) for Scene `id` (`0`–`15`):
        ```json
        {
          "scene_id": 0,
          "levels": {
            "0A1B2C": 254,
            "DDEEFF": 128
          }
        }
        ```
*   **POST** `/api/dali/scenes`
    *   Writes scene levels to DALI ballasts. Pass `255` to mask (exclude) a device from the scene:
        ```json
        {
          "scene_id": 0,
          "levels": {
            "0A1B2C": 254,
            "DDEEFF": 255
          }
        }
        ```

---

## OTA Firmware Update

### Check for Updates
*   **POST** `/api/ota/check`
*   **Description:** Asynchronously fetches the release manifest from the configured `ota_url` and updates `ota` status in `/api/info`.
*   **Response:** `200 OK` (`{"status":"ok","message":"Update check initiated"}`) or `409 Conflict`.

### Install Update
*   **POST** `/api/ota/install`
*   **Description:** Starts an HTTPS OTA firmware update and reboots upon completion.
*   **Payload (optional):**
    ```json
    {
      "url": "https://example.com/daliMQTT.bin"
    }
    ```
    If `url` is omitted or empty, the bridge installs the `firmware_url` discovered during the last `/api/ota/check`.