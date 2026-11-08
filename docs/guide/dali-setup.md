# DALI Setup & Commissioning

DaliMQTT allows you to commission, name, group, and test your DALI bus directly from the built-in WebUI without external DALI master configurators.

## 1. Bus Scanning
Navigate to the **Bus** tab in the WebUI:
*   Click **Scan Bus**.
*   The bridge performs a non-destructive scan of all 64 short addresses (`0`–`63`) for both 16-bit Control Gear (luminaires) and 24-bit Input Devices (sensors/switches), and refreshes group memberships.
*   For each luminaire found, the bridge automatically reads its static metadata in the background (GTIN from Memory Bank 0, min/max levels, power-on/failure levels, and DT8 color capabilities) and caches the map in NVS.

## 2. Commissioning New Devices
If you have brand-new, unaddressed devices connected to the bus:
*   **Commission Luminaires**: Runs the DALI `Initialise (0xFF)` + `Randomise` binary search algorithm to discover unaddressed 16-bit ballasts/drivers and sequentially assign them free short addresses (`0`–`63`). Already addressed luminaires keep their existing short addresses. During luminaire commissioning, 24-bit input devices are automatically placed into quiescent mode to prevent bus collisions.
*   **Commission Sensors (24-bit)**: Runs the DALI-2 24-bit random address binary search to assign free short addresses (`0`–`63`) to unaddressed input/control devices (buttons, occupancy sensors, light sensors).

## 3. Custom Device Names
Once devices are discovered on the **Bus** tab:
1.  Enter a descriptive **Custom Name** (e.g., `Living Room Spotlight` or `Hallway PIR`) on each device card.
2.  Click **Save Names** in the sticky bar.
3.  Custom names are stored in NVS and automatically used as entity names in Home Assistant MQTT Discovery.

## 4. Live Testing & Diagnostics
Switch to the **Devices** tab to inspect and test your bus:
*   **Luminaires**: View Short Address (`A0`–`A63`), 24-bit Long Address, Device Type (`LED (DT6)`, `Color DT8 (CCT/RGB)`), GTIN, Min/Max/Fail levels, and real-time status (`ON`, `OFF`, `FAULT`, or `Offline`). Use the live **ON/OFF** button and brightness slider (`0`–`254`) to test each ballast immediately.
*   **Input Devices**: View discovered 24-bit sensors/controllers, their Long Address / GTIN, and online status.

## 5. Group Assignments
1.  Open the **Assignments** tab and select **Group Assignments**.
2.  Each luminaire card displays a 16-chip matrix for DALI Groups `0`–`15`.
3.  Toggle group numbers to add or remove the luminaire from those groups.
4.  Click **Save Changes** to program the group memberships directly into the DALI ballasts' non-volatile memory.
5.  Use **Refresh Group Status** at any time to re-read group memberships from the physical ballasts on the bus.

## 6. Scene Configuration
1.  In the **Assignments** tab, switch to **Scene Editor**.
2.  Select a target scene (`Scene 0` through `Scene 15`). The bridge queries current scene levels from the ballasts.
3.  For each luminaire:
    *   Toggle **In Scene** vs. **Ignored (MASK)** (`255`). Masked devices will not react when that scene is recalled.
    *   Adjust the brightness slider (`0`–`254`) or use the Quick Preset for All buttons (`100%`, `50%`, `OFF`, `Exclude All`).
4.  Click **Save Scene** to store the levels directly inside the DALI ballasts.