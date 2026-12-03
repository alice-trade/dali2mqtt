# Home Assistant Integration

DaliMQTT is designed to work out-of-the-box with Home Assistant (HA) via MQTT Discovery.

## Prerequisites

1.  An MQTT Broker (such as Mosquitto) running on your network.
2.  Home Assistant with the MQTT integration configured and connected to the same broker.
3.  Home Assistant Discovery enabled on the DaliMQTT Bridge (enabled by default; configurable in WebUI under Settings -> MQTT).

## Automatic Discovery

When the bridge connects to the MQTT broker, it publishes discovery configurations under `<discovery_prefix>/...` and subscribes to `<discovery_prefix>/status` (`homeassistant/status`) so that if Home Assistant restarts, all cached device and group states are automatically replayed.

### What appears in HA?

1.  **Luminaires (`light`):**
    *   Every addressed DALI Control Gear appears as an individual device and `Light` entity (named using its custom name from the WebUI, or `DALI Light <LongAddr> (B0:SA<ShortAddr>)`).
    *   **Capabilities:** Brightness is always supported. If the ballast reports DT8 color capabilities, Color Temperature (`color_temp` with `min_mireds`/`max_mireds`) and `rgb` / `rgbw` (when 4+ RGBWAF channels are present) are enabled automatically.
    *   **Availability:** Uses dual availability (`availability_mode: "all"`), tracking both bridge LWT (`{base}/status`) and individual ballast responsiveness (`value_json.available`).
2.  **Lamp Fault Sensor (`binary_sensor`):**
    *   Each luminaire includes a diagnostic `Lamp Fault` entity (`device_class: "problem"`) that turns `ON` if the ballast reports a lamp failure bit in its DALI status byte.
3.  **DALI Groups (`light`):**
    *   DALI Groups (`0`–`15`) appear as `Light` entities (`DALI Bus 0 Group 0` .. `15`).
    *   If any luminaire assigned to a group supports DT8 Tunable White or RGB/RGBW, the group entity automatically exposes `color_temp` and/or `rgb` (`rgbw` when 4+ RGBWAF channels are present) controls.
4.  **Scenes (`select`):**
    *   A `DALI Bus 0 Scenes` select entity allows recalling DALI Scenes (`Scene 0` – `Scene 15`).
5.  **Firmware Update (`update`):**
    *   A `Firmware Update` entity on the bridge device displays the installed firmware version, notifies you when a new release is found via the OTA manifest URL, reports flashing progress percentage, and lets you trigger OTA updates directly from the Home Assistant.

## Forcing Re-Discovery

If you rename devices or change group capabilities, the bridge automatically updates discovery topics. You can also manually trigger re-publication at any time by publishing an empty message `{}` to `{base}/config/discovery/publish`.

## Troubleshooting

If devices do not appear:
1.  Verify that Home Assistant Discovery is enabled in the bridge WebUI (Settings -> MQTT) and that the Discovery Prefix matches Home Assistant (default: `homeassistant`).
2.  Ensure you have run Scan Bus in the WebUI so the device registry is populated.
3.  Publish `{}` to `dali_bridge/config/discovery/publish` or restart the bridge.