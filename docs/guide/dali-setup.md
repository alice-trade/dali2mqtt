# DALI Setup & Commissioning

DaliMQTT allows you to commission, name, group, and test your DALI bus directly from the built-in WebUI without external DALI master configurators.

## 1. Bus Scanning
Navigate to the **Devices** tab in the WebUI:
*   Click **Scan**.
*   The bridge performs a non-destructive scan of all 64 short addresses (`0`–`63`) for both 16-bit Control Gear (luminaires) and 24-bit Input Devices (sensors/switches), and refreshes group memberships.
*   For each luminaire found, the bridge automatically reads its static metadata in the background (GTIN from Memory Bank 0, min/max levels, power-on/failure levels, and DT8 color capabilities) and caches the map in NVS.

## 2. Commissioning New Devices
If you have brand-new, unaddressed devices connected to the bus, open the **Commission** menu on the **Devices** tab:
*   **Luminaires (Gear)**: Runs the DALI `Initialise (0xFF)` + `Randomise` binary search algorithm to discover unaddressed 16-bit ballasts/drivers and sequentially assign them free short addresses (`0`–`63`). Already addressed luminaires keep their existing short addresses. During luminaire commissioning, 24-bit input devices are automatically placed into quiescent mode to prevent bus collisions.
*   **Input Devices (24-bit)**: Runs the DALI-2 24-bit random address binary search to assign free short addresses (`0`–`63`) to unaddressed input/control devices (buttons, occupancy sensors, light sensors).

## 3. Custom Device Names
On the **Devices** tab:
1.  Click the edit icon next to any luminaire or input device (or double-click its name).
2.  Enter a descriptive name (e.g., `Living Room Spotlight` or `Hallway PIR`) and confirm.
3.  Custom names are stored in NVS and automatically used as entity names in Home Assistant MQTT Discovery.

## 4. Live Control & Diagnostics
Use the **Devices** tab to filter (`All`, `Lights`, `Inputs`, `Issues`), search by name/address/GTIN, and test your bus:
*   **Luminaires**: View Short Address (`A0`–`A63`), 24-bit Long Address, Device Type (`DT6`, `DT8 CCT/RGB`), and online/fault status. Use **Blink** to identify a luminaire, toggle **ON/OFF**, adjust brightness (`0`–`254`), or expand parameters (`Min / Max`, `Power-on`, `System fail`, `GTIN`).
*   **Input Devices**: View discovered 24-bit sensors/controllers, their Long Address, GTIN, and online/offline status.
*   **Removing Offline Devices**: Offline luminaires and input devices show a remove button to clear stale entries from the registry, custom names, and Home Assistant Discovery. Physically connected devices will reappear on the next **Scan**.

## 5. Group Assignments
1.  Open the **Groups & Scenes** tab and select **Groups**.
2.  Switch between **By Group** (select `G0`–`G15`, toggle member luminaires, and test the group live with **ON/OFF** and the brightness slider) and **By Device** (16-chip matrix for groups `0`–`15`).
3.  Click **Save** in the bottom bar to program group membership changes directly into the DALI ballasts' non-volatile memory.
4.  Use **Sync from bus** at any time to re-read group memberships from the physical ballasts.

## 6. Scene Configuration
1.  In the **Groups & Scenes** tab, switch to **Scenes**.
2.  Select a target scene (`S0`–`S15`). The bridge queries current scene levels from the ballasts.
3.  For each luminaire:
    *   Toggle the switch to include the luminaire in the scene or exclude it (`MASK` / `255`).
    *   Adjust the brightness slider (`0`–`254`) or use the preset buttons (`100%`, `50%`, `OFF`, `Exclude all`).
4.  Click **Save Scene** to store the levels directly inside the DALI ballasts.