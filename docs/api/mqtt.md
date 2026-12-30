# MQTT API Reference

The bridge uses a structured topic hierarchy rooted at `{base}`. Base Topic defaults to `dali_bridge` (configurable in WebUI or via `CONFIG_DALI2MQTT_MQTT_BASE_TOPIC`).

::: tip
*   `{long_addr}` is the 6-character uppercase hexadecimal 24-bit address of a device (e.g., `0A1B2C`).
*   `{bus_id}` is the DALI bus index (defaults to `0`).
*   `{short_addr}` is the DALI short address (`0`–`63`).
*   `{group_id}` is the DALI Group ID (`0`–`15`).
:::

---

## Lighting Control

### Control Single Device
**Topic:** `{base}/light/{long_addr}/set`
**Payload:** JSON
```json
{
  "state": "ON",
  "brightness": 254,
  "color_temp": 300,
  "color": {
    "r": 254,
    "g": 128,
    "b": 0,
    "w": 0,
    "a": 0,
    "f": 0
  }
}
```
*   `state`: `"ON"` or `"OFF"` (optional if `brightness` is provided).
*   `brightness`: `0`–`254` (clamped automatically).
*   `color_temp`: Color temperature in Mireds for DT8 Tunable White (`Tc`) devices.
*   `color`: RGB (`r`, `g`, `b`) and optional `w`, `a`, `f` channels (`0`–`254`) for DT8 RGBWAF devices.

### Control Single Device by Short Address
**Topic:** `{base}/light/bus/{bus_id}/short/{short_addr}/set`
**Payload:** Same JSON structure as Single Device by Long Address.

### Control Group
**Topic:** `{base}/light/bus/{bus_id}/group/{group_id}/set`
**Payload:** Same JSON structure as Single Device (supports `state`, `brightness`, `color_temp`, and `color`).

### Broadcast
**Topic:** `{base}/light/broadcast/set`
**Payload:** JSON with `state` (`"ON"` / `"OFF"`) or `brightness` (`0`–`254`). Sent to `0xFE` (Broadcast) and automatically schedules a staggered state sync across all registered luminaires.

### Scene Recall
**Topic:** `{base}/scene/bus/{bus_id}/set`
**Payload:**
*   String format (used by Home Assistant): `"Scene 5"`
*   JSON format:
    ```json
    {
      "scene": 5
    }
    ```
    (`scene`: `0`–`15`).

---

## State & Telemetry

### Device State
**Topic:** `{base}/light/{long_addr}/state`
**Retain:** `false`
**Payload:**
```json
{
  "state": "ON",
  "brightness": 200,
  "status_byte": 4,
  "available": true,
  "lamp_failure": false,
  "gear_failure": false,
  "color_mode": "rgbw",
  "color": {
    "r": 254,
    "g": 128,
    "b": 0,
    "w": 200
  }
}
```

### Group State
**Topic:** `{base}/light/bus/{bus_id}/group/{group_id}/state`
**Retain:** `false`
**Payload:**
```json
{
  "state": "ON",
  "brightness": 200,
  "color_temp": 300,
  "color": {
    "r": 254,
    "g": 128,
    "b": 0,
    "w": 200
  }
}
```

### Device Attributes (Static Metadata)
**Topic:** `{base}/light/{long_addr}/attributes`
**Retain:** `true` (QoS 1)
**Payload:**
```json
{
  "short_address": 5,
  "bus": 0,
  "device_type": 6,
  "gtin": "040083219876",
  "dev_min_level": 1,
  "dev_max_level": 254,
  "dev_power_on_level": 254,
  "dev_system_failure_level": 254
}
```

### Device Group Memberships
**Topic:** `{base}/light/{long_addr}/groups`
**Retain:** `true` (QoS 1)
**Payload:**
```json
{
  "groups": [0, 2, 5]
}
```

### Bridge Availability & System Diagnostics
*   **`{base}/status`** (Retain: `true`, QoS 1): `online` or `offline` (LWT).
*   **`{base}/system/fault`** (Retain: `true`, QoS 1): Physical DALI bus health status:
    *   `{"bus_fault": "none"}`
    *   `{"bus_fault": "short_circuit_or_no_power"}` (triggered if the DALI line is stuck low/active for > 500 ms).
*   **`{base}/system/stats`** (Retain: `false`, QoS 0): Periodic bridge telemetry published every `telemetry_interval_sec`:
    ```json
    {
      "uptime_seconds": 3600,
      "free_heap": 184320,
      "bus_stats": {
        "tx_frames": 1240,
        "rx_frames": 890,
        "collisions": 0,
        "noise_corrupted": 0,
        "timeouts": 0,
        "tx_retries": 0
      }
    }
    ```
*   **`{base}/version`** (Retain: `true`): Firmware version string (e.g., `0.16.0`).
*   **`{base}/build_time`** (Retain: `true`): ISO-8601 build timestamp.
*   **`{base}/ip_addr`** (Retain: `true`): Bridge IPv4 address (updated on connect and every telemetry interval).

---

## Control Devices & Events

Events from DALI-2 push buttons, occupancy sensors (Part 303), and light sensors (Part 304).

**Topic:** `{base}/event/{type}/{address}`
*   `{base}/event/long/{long_addr}` — short-addressed device mapped in registry (`long_addr` is 6-char HEX, e.g. `FD0001`).
*   `{base}/event/short/{short_addr}` — unmapped short-addressed device (`0`–`63`).
*   `{base}/event/group/{device_group}` — device group addressing (`0`–`31`).
*   `{base}/event/instance_group/{instance_group}` — instance group addressing (`0`–`31`).
*   `{base}/event/instance/{instance_type}/{instance_number}` — instance addressing.

**Payload:**
```json
{
  "type": "event",
  "bus": 0,
  "address_type": "short",
  "address": 1,
  "instance": 0,
  "instance_type": 3,
  "event_code": 3,
  "occupied": true,
  "movement": true
}
```
*   `address_type`: `"long"`, `"short"`, `"group"`, `"instance_group"`, or `"instance"`.
*   Depending on `address_type`, the source identifier is placed in `"address"` (`long`/`short`), `"group"` (`group`), or `"instance_group"` (`instance_group`), and omitted for `instance`.
*   When `instance_type == 3` (Occupancy Sensor, IEC 62386-303), boolean `"occupied"` and `"movement"` fields are added for valid Part 303 events.
*   When `instance_type == 4` (Light Sensor, IEC 62386-304), `"illuminance_raw"` (10-bit relative illuminance, `0`–`1023`) is added.

---

## Bus Access & Sniffer Monitor

### Live Bus Monitor
**Topic:** `{base}/raw/monitor`

Disabled by default. Enable via the WebUI or by publishing `{"raw_monitor_enabled": true}` to `{base}/config/set` (triggers a reboot). When enabled, a message is published for every frame (both external and bridge-transmitted), reply, or collision on the DALI bus:
```json
{
  "type": "fwd16",
  "bits": 16,
  "data": "FE80",
  "value": 65152
}
```
`type` can be `"fwd16"`, `"fwd24"`, `"back8"`, `"collision"`, or `"noise"`.

### Transmit Raw Frame
**Topic:** `{base}/raw/tx`
**Payload:**
```json
{
  "id": "tx_01",
  "data": "0B90",
  "bits": 16,
  "dt": 8,
  "twice": false,
  "query": true
}
```
*   `data` (or `frame`): Hex string (e.g. `"0B90"` or `"0xC10000"`), integer, or a JSON array of frames (e.g. `["C300", "A303", "0BC5"]`).
*   `bits` *(optional)*: `16` or `24` (auto-detected from hex length or value if omitted).
*   `dt` *(optional)*: Prepend `ENABLE_DEVICE_TYPE X` (e.g. `8` for DT8) atomically before the frame.
*   `twice`: `true` to send the frame (or the last frame in an array) twice within 40 ms.
*   `query`: `true` to wait for an 8-bit backward frame reply.
*   `id`: Optional correlation ID. If `id` is provided or `query` is `true`, the result is published to **`{base}/raw/rx`**:
    ```json
    {
      "id": "tx_01",
      "status": "ok",
      "data": "04",
      "value": 4
    }
    ```

---

## Synchronization & Cache Replay

### Replay All Cached States
**Topic:** `{base}/cmd/query`
**Payload:** `{}` (or empty)
Immediately republishes all cached device states, static attributes, and group states from RAM to MQTT without polling the physical DALI bus.

### Poll / Sync Request
**Topic:** `{base}/cmd/sync`
*   **Single Device:**
    ```json
    {
      "address": "0A1B2C",
      "delay_ms": 0
    }
    ```
*   **Broadcast Staggered Sync:**
    ```json
    {
      "addr_type": "broadcast",
      "delay_ms": 200,
      "stagger_ms": 1400
    }
    ```

---

## Configuration & Bus Management

### System Configuration
*   **Get Config:** Publish `{}` to `{base}/config/get` -> Response on `{base}/config/get/response`.
*   **Set Config:** Publish JSON (same fields as HTTP `POST /api/config`) to `{base}/config/set` -> Response `{"status":"ok","reboot":false}` on `{base}/config/set/response`.

### Bus Scan & Commissioning
*   **Scan Bus:** `{base}/config/bus/scan` (Payload: `{}`)
*   **Commission 16-bit Luminaires:** `{base}/config/bus/initialize` (Payload: `{}`)
*   **Commission 24-bit Input Devices:** `{base}/config/input_device/initialize` (Payload: `{}`)
*   **Sync Status Topic:** `{base}/config/bus/sync_status`
    Publishes progress updates such as `{"status":"scanning"}` and `{"status":"idle","last_action":"scan_complete"}`.

### Group Configuration
*   **Get All Groups:** Publish `{}` to `{base}/config/group/get` -> Response `{"0A1B2C": [0, 1]}` on `{base}/config/group/get/response`.
*   **Refresh Groups from Bus:** Publish `{}` to `{base}/config/group/refresh` -> Queries all devices on the bus and publishes updated memberships to `{base}/config/group/get/response`.
*   **Add / Remove Device from Group:**
    **Topic:** `{base}/config/group/set`
    ```json
    {
      "long_address": "0A1B2C",
      "group": 0,
      "state": "add"
    }
    ```
    (`state`: `"add"` or `"remove"`). Publishes updated membership to `{base}/light/0A1B2C/groups`.

### Scene Configuration
*   **Query Scene Levels:**
    **Topic:** `{base}/config/scene/get`
    **Payload:** `{"scene": 0, "bus": 0}`
    **Response Topic:** `{base}/config/scene/get/response` -> `{"bus": 0, "scene": 0, "levels": {"0A1B2C": 254}}`.
*   **Save Scene Levels:**
    **Topic:** `{base}/config/scene/set`
    **Payload:**
    ```json
    {
      "scene": 0,
      "bus": 0,
      "levels": {
        "0A1B2C": 254,
        "DDEEFF": 128
      }
    }
    ```
    (or single device: `{"scene": 0, "address": "0A1B2C", "level": 254}`).
    **Response Topic:** `{base}/config/scene/set/response` -> `{"status":"ok","scene":0}`.

### Custom Device Names
*   **Get Names:** Publish `{}` to `{base}/config/names/get` -> Response `{"0A1B2C": "Kitchen"}` on `{base}/config/names/get/response`.
*   **Set Names:** Publish `{"0A1B2C": "Kitchen"}` to `{base}/config/names/set` -> Merges names into NVS (pass `null` or `""` to delete an entry), republishes Home Assistant Discovery if enabled, and responds on `{base}/config/names/set/response`.

### Remove Device
**Topic:** `{base}/config/device/remove`
**Payload:**
```json
{
  "long_address": "0A1B2C"
}
```
*(Also accepts `"address"`.)*

**Response Topic:** `{base}/config/device/remove/response` -> `{"status":"ok","address":"0A1B2C"}` or `{"status":"error","message":"..."}`.

Removes the device from the registry and NVS cache. For luminaires, clears retained `{base}/light/{long_addr}/attributes`, `{base}/light/{long_addr}/groups`, and Home Assistant Discovery config topics.

### Home Assistant Discovery Trigger
*   **Topic:** `{base}/config/discovery/publish` (Payload: `{}`)
*   Forces the bridge to republish all Home Assistant MQTT Discovery topics.

---

## OTA Firmware Updates

### Update Status
**Topic:** `{base}/ota/status` (Retain: `true` for `idle`/`success`)
```json
{
  "status": "in_progress",
  "version": "0.16.0",
  "partition": "ota_0",
  "pending_verify": false,
  "percentage": 45,
  "message": "Flashing firmware..."
}
```
`status`: `"idle"`, `"in_progress"`, `"success"`, or `"failed"`.

### Trigger Update from URL
**Topic:** `{base}/ota/update`
*   Plain HTTP/HTTPS URL string: `http://192.168.1.10:8000/daliMQTT.bin`
*   JSON with optional SHA-256 verification:
    ```json
    {
      "url": "http://192.168.1.10:8000/daliMQTT.bin",
      "sha256": "optional_64_char_hex_sha256"
    }
    ```