---
layout: home

hero:
  name: "DaliMQTT Bridge"
  text: "Professional DALI Control for ESP32"
  tagline: "Bridge your DALI lighting directly to MQTT and Home Assistant over Wi-Fi or Ethernet."
  actions:
    - theme: brand
      text: Get Started
      link: /guide/getting-started
    - theme: alt
      text: View on GitHub
      link: https://github.com/alice-trade/dali2mqtt

features:
  - title: Fully Featured DALI Engine
    details: Supports addressing, groups, scenes, DT8 (Color Temp & RGB) and Input Devices (Motion/Switches).
    icon: 💡
  - title: Home Assistant Discovery
    details: Devices automatically appears in Home Assistant using MQTT Discovery. Bidirectional sync.
    icon: 🔌
  - title: Commissioning
    details: Built-in Web interface interface for commissioning, addressing, grouping, and configuration.
    icon: 🖥
  - title: JS SDK Included
    details: Comes with DaliMQX - a TypeScript library to easily build custom Node.js/TS integrations.
    icon: 📦
---

## Architecture

The **DaliMQTT** firmware runs on ESP32-S3, ESP32-C6, or ESP32, acting as a real-time bridge between a physical DALI Bus and your MQTT Broker over Wi-Fi or Ethernet.

```mermaid
graph LR
    HA[Home Assistant] <--> MQTT((MQTT Broker))
    JS[NodeJS / DaliMQX] <--> MQTT
    MQTT <--> ESP[ESP32 DaliMQTT]
    ESP <--> DALI[DALI Bus]
    DALI <--> L1((Light 1))
    DALI <--> L2((Light 2))
    DALI <--> S1((Switch))
```

### Key Specs
*   **Protocol:** IEC 62386 DALI & DALI-2 (16-bit Forward, 24-bit Forward, and 8-bit Backward frames with collision detection & backoff)
*   **Control:** DAPC Dimming, Groups (0–15), Scenes (0–15), Broadcast, and Raw Frame TX/RX
*   **DT8 Color Control:** Tunable White (`Tc` in Mireds) & RGB / RGBWAF color channels
*   **DALI-2 Control Devices:** 24-bit commissioning and event decoding for buttons, occupancy sensors (Part 303), and light sensors (Part 304 Lux conversion)