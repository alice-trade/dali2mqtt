// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mqtt/HomeAssistantDiscovery.hxx"
#include "utils/DaliLongAddrConversions.hxx"
#include "utils/DaliNamingUtils.hxx"
#include "utils/JsonArenaAllocator.hxx"
#include <ArduinoJson.h>
#include <esp_log.h>

namespace daliMQTT {

static constexpr char TAG[] = "HADiscovery";

HomeAssistantDiscovery::HomeAssistantDiscovery(MqttClient& client, DaliDeviceRegistry& registry)
    : m_mqtt(client), m_registry(registry) {}

void HomeAssistantDiscovery::publishAll(const ConfigStructure& config) const {
    if (!config.hassDiscoveryEnabled || !m_mqtt.isConnected())
        return;

    ESP_LOGI(TAG, "Publishing Home Assistant MQTT Discovery (Prefix: %s)...", config.hassDiscoveryPrefix.c_str());

    {
        std::lock_guard<std::mutex> namesLock(m_namesMutex);
        m_namesArena.reset();
        memory::JsonArenaAllocator namesAllocator(m_namesArena);
        JsonDocument namesDoc(&namesAllocator);
        if (!utils::loadDeviceNames(namesDoc, m_namesArena)) {
            namesDoc.to<JsonObject>();
        }
        const JsonObjectConst namesObj = namesDoc.as<JsonObjectConst>();

        const size_t devCount = m_registry.getDeviceCount();
        for (size_t i = 0; i < devCount; ++i) {
            const auto devOpt = m_registry.getDeviceAt(i);
            if (!devOpt)
                break;
            if (const auto* gear = etl::get_if<ControlGear>(&(*devOpt))) {
                publishLight(*gear, config, &namesObj);
            }
        }
    }

    publishBusFaultSensor(config);

    for (uint8_t b = 0; b < DaliDeviceRegistry::BusCount; ++b) {
        for (uint8_t g = 0; g < 16; ++g) {
            publishGroup(b, g, config);
        }
        publishSceneSelector(b, config);
    }

    ESP_LOGI(TAG, "Home Assistant Discovery published successfully.");
}

void HomeAssistantDiscovery::publishLight(const ControlGear& gear, const ConfigStructure& config,
                                          const JsonObjectConst* customNames) const {
    const auto addrStr = utils::longAddressToString(gear.longAddress);
    const uint8_t busId = gear.internalAddress.bus();
    const uint8_t shortAddr = gear.internalAddress.shortAddr();

    char uniqueId[64];
    snprintf(uniqueId, sizeof(uniqueId), "dali_%s_b%d_la_%s", config.clientId.c_str(), busId, addrStr.data());

    char topicBuf[128];
    char stateTopic[128];
    snprintf(stateTopic, sizeof(stateTopic), "%s/light/%s/state", config.mqttBaseTopic.c_str(), addrStr.data());

    char nameBuf[96]{};
    bool hasCustomName = false;
    if (customNames != nullptr) {
        if ((*customNames)[addrStr.data()].is<const char*>()) {
            const char* resolvedName = (*customNames)[addrStr.data()].as<const char*>();
            if (resolvedName && resolvedName[0] != '\0') {
                snprintf(nameBuf, sizeof(nameBuf), "%s", resolvedName);
                hasCustomName = true;
            }
        }
    } else {
        std::lock_guard<std::mutex> lock(m_namesMutex);
        hasCustomName = utils::getDeviceCustomName(addrStr.data(), nameBuf, sizeof(nameBuf), m_namesArena);
    }

    if (!hasCustomName) {
        snprintf(nameBuf, sizeof(nameBuf), "DALI Light %s (B%d:SA%d)", addrStr.data(), busId, shortAddr);
    }

    char devIdent[64];
    snprintf(devIdent, sizeof(devIdent), "dali_light_%s", addrStr.data());

    {
        JsonDocument doc;
        doc["name"] = nameBuf;
        doc["unique_id"] = uniqueId;
        doc["schema"] = "json";
        doc["state_topic"] = stateTopic;

        snprintf(topicBuf, sizeof(topicBuf), "%s/light/%s/set", config.mqttBaseTopic.c_str(), addrStr.data());
        doc["command_topic"] = topicBuf;
        doc["brightness"] = true;
        doc["availability_mode"] = "all";

        auto avList = doc["availability"].to<JsonArray>();
        auto bridgeAv = avList.add<JsonObject>();
        snprintf(topicBuf, sizeof(topicBuf), "%s%s", config.mqttBaseTopic.c_str(),
                 CONFIG_DALI2MQTT_MQTT_AVAILABILITY_TOPIC);
        bridgeAv["topic"] = topicBuf;
        bridgeAv["payload_available"] = CONFIG_DALI2MQTT_MQTT_PAYLOAD_ONLINE;
        bridgeAv["payload_not_available"] = CONFIG_DALI2MQTT_MQTT_PAYLOAD_OFFLINE;

        auto deviceAv = avList.add<JsonObject>();
        deviceAv["topic"] = stateTopic;
        deviceAv["value_template"] = "{{ 'online' if value_json.available else 'offline' }}";
        deviceAv["payload_available"] = "online";
        deviceAv["payload_not_available"] = "offline";

        if (gear.color.has_value()) {
            const JsonArray modes = doc["supported_color_modes"].to<JsonArray>();
            if (gear.color->supportsTc) {
                modes.add("color_temp");
                doc["min_mireds"] = gear.color->minMireds.value_or(153);
                doc["max_mireds"] = gear.color->maxMireds.value_or(500);
            }
            if (gear.color->supportsRgb) {
                modes.add(gear.color->rgbChannels >= 4 ? "rgbw" : "rgb");
            }
        }

        const auto devObj = doc["device"].to<JsonObject>();
        devObj["identifiers"].add(devIdent);
        devObj["name"] = nameBuf;
        devObj["via_device"] = config.clientId.c_str();

        snprintf(topicBuf, sizeof(topicBuf), "%s/light/%s/config", config.hassDiscoveryPrefix.c_str(), uniqueId);
        std::lock_guard<std::mutex> lock(m_bufMutex);
        serializeJson(doc, m_payloadBuf, sizeof(m_payloadBuf));
        m_mqtt.publish(topicBuf, m_payloadBuf, 1, true);
    }

    {
        snprintf(uniqueId, sizeof(uniqueId), "dali_%s_b%d_la_%s_fault", config.clientId.c_str(), busId, addrStr.data());
        snprintf(topicBuf, sizeof(topicBuf), "%s/binary_sensor/%s/config", config.hassDiscoveryPrefix.c_str(),
                 uniqueId);

        JsonDocument faultDoc;
        faultDoc["name"] = "Lamp Fault";
        faultDoc["unique_id"] = uniqueId;
        faultDoc["device_class"] = "problem";
        faultDoc["entity_category"] = "diagnostic";
        faultDoc["state_topic"] = stateTopic;
        faultDoc["value_template"] = "{{ 'ON' if value_json.lamp_failure else 'OFF' }}";
        faultDoc["payload_on"] = "ON";
        faultDoc["payload_off"] = "OFF";
        faultDoc["device"]["identifiers"].add(devIdent);

        std::lock_guard<std::mutex> lock(m_bufMutex);
        serializeJson(faultDoc, m_payloadBuf, sizeof(m_payloadBuf));
        m_mqtt.publish(topicBuf, m_payloadBuf, 1, true);
    }
}

void HomeAssistantDiscovery::publishGroup(const uint8_t busId, const uint8_t groupId,
                                          const ConfigStructure& config) const {
    char uniqueId[64];
    snprintf(uniqueId, sizeof(uniqueId), "dali_%s_b%d_grp_%d", config.clientId.c_str(), busId, groupId);

    char discTopic[128];
    snprintf(discTopic, sizeof(discTopic), "%s/light/%s/config", config.hassDiscoveryPrefix.c_str(), uniqueId);

    char stateTopic[128], cmdTopic[128], avTopic[128];
    snprintf(stateTopic, sizeof(stateTopic), "%s/light/bus/%d/group/%d/state", config.mqttBaseTopic.c_str(), busId,
             groupId);
    snprintf(cmdTopic, sizeof(cmdTopic), "%s/light/bus/%d/group/%d/set", config.mqttBaseTopic.c_str(), busId, groupId);
    snprintf(avTopic, sizeof(avTopic), "%s%s", config.mqttBaseTopic.c_str(), CONFIG_DALI2MQTT_MQTT_AVAILABILITY_TOPIC);

    JsonDocument doc;
    char nameBuf[48];
    snprintf(nameBuf, sizeof(nameBuf), "DALI Bus %d Group %d", busId, groupId);

    doc["name"] = nameBuf;
    doc["unique_id"] = uniqueId;
    doc["schema"] = "json";
    doc["state_topic"] = stateTopic;
    doc["command_topic"] = cmdTopic;
    doc["brightness"] = true;
    doc["availability_topic"] = avTopic;

    bool groupSupportsTc = false;
    bool groupSupportsRgb = false;
    bool groupSupportsRgbw = false;
    m_registry.getGroupColorCapabilities(busId, groupId, groupSupportsTc, groupSupportsRgb, groupSupportsRgbw);

    if (groupSupportsTc || groupSupportsRgb) {
        const auto modes = doc["supported_color_modes"].to<JsonArray>();
        if (groupSupportsTc) {
            modes.add("color_temp");
            doc["min_mireds"] = 153;
            doc["max_mireds"] = 500;
        }
        if (groupSupportsRgb) {
            modes.add(groupSupportsRgbw ? "rgbw" : "rgb");
        }
    }

    const auto devObj = doc["device"].to<JsonObject>();
    devObj["identifiers"].add(config.clientId.c_str());
    devObj["name"] = config.clientId.c_str();
    devObj["model"] = "ESP32 DALI Gateway";

    std::lock_guard<std::mutex> lock(m_bufMutex);
    serializeJson(doc, m_payloadBuf, sizeof(m_payloadBuf));
    m_mqtt.publish(discTopic, m_payloadBuf, 1, true);
}

void HomeAssistantDiscovery::publishSceneSelector(const uint8_t busId, const ConfigStructure& config) const {
    char uniqueId[64];
    snprintf(uniqueId, sizeof(uniqueId), "dali_%s_b%d_scenes", config.clientId.c_str(), busId);

    char discTopic[128];
    snprintf(discTopic, sizeof(discTopic), "%s/select/%s/config", config.hassDiscoveryPrefix.c_str(), uniqueId);

    char cmdTopic[128], avTopic[128];
    snprintf(cmdTopic, sizeof(cmdTopic), "%s/scene/bus/%d/set", config.mqttBaseTopic.c_str(), busId);
    snprintf(avTopic, sizeof(avTopic), "%s%s", config.mqttBaseTopic.c_str(), CONFIG_DALI2MQTT_MQTT_AVAILABILITY_TOPIC);

    JsonDocument doc;
    char nameBuf[48];
    snprintf(nameBuf, sizeof(nameBuf), "DALI Bus %d Scenes", busId);

    doc["name"] = nameBuf;
    doc["unique_id"] = uniqueId;
    doc["command_topic"] = cmdTopic;
    doc["availability_topic"] = avTopic;

    const JsonArray options = doc["options"].to<JsonArray>();
    for (int i = 0; i < 16; ++i) {
        char sName[16];
        snprintf(sName, sizeof(sName), "Scene %d", i);
        options.add(sName);
    }

    doc["device"]["identifiers"].add(config.clientId.c_str());

    std::lock_guard<std::mutex> lock(m_bufMutex);
    serializeJson(doc, m_payloadBuf, sizeof(m_payloadBuf));
    m_mqtt.publish(discTopic, m_payloadBuf, 1, true);
}

void HomeAssistantDiscovery::publishBusFaultSensor(const ConfigStructure& config) const {
    char uniqueId[64];
    snprintf(uniqueId, sizeof(uniqueId), "dali_%s_bus_fault", config.clientId.c_str());

    char discTopic[128];
    snprintf(discTopic, sizeof(discTopic), "%s/binary_sensor/%s/config", config.hassDiscoveryPrefix.c_str(), uniqueId);

    char stateTopic[128], avTopic[128];
    snprintf(stateTopic, sizeof(stateTopic), "%s/system/fault", config.mqttBaseTopic.c_str());
    snprintf(avTopic, sizeof(avTopic), "%s%s", config.mqttBaseTopic.c_str(), CONFIG_DALI2MQTT_MQTT_AVAILABILITY_TOPIC);

    JsonDocument doc;
    doc["name"] = "DALI Bus Fault";
    doc["unique_id"] = uniqueId;
    doc["device_class"] = "problem";
    doc["entity_category"] = "diagnostic";
    doc["state_topic"] = stateTopic;
    doc["value_template"] = "{{ 'ON' if value_json.get('bus_fault', 'none') != 'none' else 'OFF' }}";
    doc["payload_on"] = "ON";
    doc["payload_off"] = "OFF";
    doc["availability_topic"] = avTopic;
    doc["payload_available"] = CONFIG_DALI2MQTT_MQTT_PAYLOAD_ONLINE;
    doc["payload_not_available"] = CONFIG_DALI2MQTT_MQTT_PAYLOAD_OFFLINE;

    const auto devObj = doc["device"].to<JsonObject>();
    devObj["identifiers"].add(config.clientId.c_str());
    devObj["name"] = config.clientId.c_str();
    devObj["model"] = "ESP32 DALI Gateway";
    devObj["sw_version"] = DALIMQTT_VERSION;

    std::lock_guard<std::mutex> lock(m_bufMutex);
    serializeJson(doc, m_payloadBuf, sizeof(m_payloadBuf));
    m_mqtt.publish(discTopic, m_payloadBuf, 1, true);
}

} // namespace daliMQTT