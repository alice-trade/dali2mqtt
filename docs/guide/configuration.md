# Configuration Guide

Configuration is persisted in NVS on the ESP32. You can view and modify settings at runtime via the WebUI (`Settings` tab), or MQTT (`{base}/config/get` and `{base}/config/set`).

## Runtime Configuration Parameters

### Network Settings

| JSON Field | Default | Description |
| :--- | :--- | :--- |
| `wifi_ssid` | `""` | SSID of your 2.4 GHz Wi-Fi network (when compiled with Wi-Fi backend). |
| `wifi_password` | `""` | Password for the Wi-Fi network. |
| `http_domain` | `"dalimqtt"` | mDNS hostname prefix. Accessible at `http://<http_domain>.local`. |
| `http_user` | `"admin"` | Username for WebUI & HTTP API Basic Authentication. |
| `http_pass` | `"dalimqttbrg12321"` | Password for WebUI & HTTP API Basic Authentication (`"admin"` in Debug builds). |

### MQTT & Home Assistant Settings

| JSON Field | Default | Description |
| :--- | :--- | :--- |
| `mqtt_uri` | `""` | Full broker URI, e.g., `mqtt://192.168.1.10:1883` or `mqtts://broker:8883`. |
| `mqtt_user` | `""` | MQTT username (optional). |
| `mqtt_pass` | `""` | MQTT password (optional). |
| `mqtt_ca_cert` | `""` | Optional PEM-encoded TLS CA certificate for `mqtts://` connections.|
| `client_id` | `"dali_<mac>"` | Unique MQTT Client ID, mDNS instance name, and Home Assistant device identifier. |
| `mqtt_base_topic` | `"dali_bridge"` | Root MQTT topic prefix for all bridge topics. |
| `hass_discovery_enabled` | `true` | Automatically publish Home Assistant MQTT Discovery payloads. |
| `hass_discovery_prefix` | `"homeassistant"` | Home Assistant discovery topic prefix. |

### DALI & System Maintenance

| JSON Field | Default | Description |
| :--- | :--- | :--- |
| `buses` | `[{...}]` | Array of DALI bus hardware configs: `enabled` (`true`), `rx_pin`, `tx_pin`, `invert_rx` (`true` — active-low RX input), and `invert_tx` (`false` — active-high TX drive). Changing bus parameters triggers a reboot. |
| `dali_poll_interval_ms` | `300000` | Full cycle interval (in ms, min `500`) for background round-robin polling of DALI devices. |
| `raw_monitor_enabled` | `false` | Stream all raw DALI bus frames (`fwd16`, `fwd24`, `back8`, `collision`, `noise`) to `{base}/raw/monitor` (requires reboot). |
| `telemetry_interval_sec` | `60` | Interval in seconds (`10`–`86400`, or `0` to disable) for publishing periodic bridge telemetry (`ip_addr` and `system/stats`). |
| `syslog_enabled` | `false` | Enable forwarding ESP-IDF logs over UDP port 514 to a remote Syslog server. |
| `syslog_server` | `""` | IPv4 address or hostname of the remote Syslog server. |

---

## Updating Configuration via MQTT

You can push a partial or complete JSON configuration object to `{base}/config/set`. The bridge validates and saves the settings to NVS, responds on `{base}/config/set/response`, and automatically reboots if network/mDNS, MQTT, Client ID, HA discovery prefix, syslog, or DALI bus settings were changed.

**Topic:** `dali_bridge/config/set`
**Payload Example:**
```json
{
  "dali_poll_interval_ms": 120000,
  "syslog_enabled": true,
  "syslog_server": "192.168.1.50",
  "hass_discovery_enabled": true
}
```

**Response (`dali_bridge/config/set/response`):**
```json
{
  "status": "ok",
  "reboot": false
}
```

---

## Compile-Time Configuration

For custom hardware or headless deployments, run `./build.sh menuconfig` (under **`DALI MQTT Bridge Settings`**) or pass CMake flags:

| CMake Option / Kconfig | Description |
| :--- | :--- |
| `-DENABLE_ETHERNET=ON` (`CONFIG_DALI2MQTT_NET_ETHERNET`) | Use Ethernet (SPI W5500 or ESP32 Internal RMII LAN8720/IP101) instead of Wi-Fi. SPI pins are configurable in `menuconfig`. |
| `-DDISABLE_WEBUI=ON` (`CONFIG_DALI2MQTT_ENABLE_WEBUI=n`) | Strip the HTTP server and embedded WebUI assets to reduce Flash and RAM usage. |
| `-DDISABLE_HASS_DISCOVERY=ON` | Disable Home Assistant Auto-Discovery by default. |
| `-DENABLE_LTO=ON` | Enable Link-Time Optimization for smaller, faster production binaries. |
| `CONFIG_DALI2MQTT_PRECONFIGURED=y` | Headless Deployment Mode: Embed Wi-Fi STA and MQTT broker credentials at compile time so the device skips Provisioning AP mode on first boot. |