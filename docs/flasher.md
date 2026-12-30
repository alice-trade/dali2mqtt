# Flash firmware

Flash **Dali2MQTT** directly from your browser using [ESP Web Flasher](https://github.com/esphome/esp-web-tools)

<EspFlasher />

## Requirements

- **Browser:** Chrome, Edge, or Opera (Desktop, Web Serial API over HTTPS).
- **Board:** ESP32-C6, ESP32-S3, or ESP32 connected via a data USB cable.
- If the board does not enter download mode automatically, hold the **BOOT** button while clicking **Connect & Flash**.

## After Flashing

1. Connect to the provisioning Wi-Fi AP `DALI-MQTT-Bridge` (password `bridge123`), or connect the Ethernet cable.
2. Open `http://192.168.4.1` (when Wi-Fi AP) or `http://dalimqtt.local`.
3. Sign in ([see default credentials in Getting Started](/guide/getting-started#provisioning-mode-first-boot)) and complete the Setup Wizard.