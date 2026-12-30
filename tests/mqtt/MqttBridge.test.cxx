// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mqtt/MqttBridge.hxx"
#include "MqttBridgeTestPeer.hxx"
#include "MqttPublishSpy.hxx"
#include "mqtt/HomeAssistantDiscovery.hxx"
#include "mqtt/MqttClient.hxx"
#include "system/Application.hxx"
#include "utils/DaliNamingUtils.hxx"
#include "utils/NvsHandle.hxx"
#include <cstdio>
#include <cstring>
#include <memory>
#include <unity.h>

namespace {

void clearTestDaliAndNamesNvs() {
    {
        const NvsHandle regNvs(daliMQTT::NVS_DALI_NAMESPACE, NVS_READWRITE);
        if (regNvs) {
            nvs_erase_all(regNvs.get());
            nvs_commit(regNvs.get());
        }
    }
    {
        const NvsHandle namesNvs(daliMQTT::NVS_NAMES_NAMESPACE, NVS_READWRITE);
        if (namesNvs) {
            nvs_erase_all(namesNvs.get());
            nvs_commit(namesNvs.get());
        }
    }
}

} // namespace

using namespace daliMQTT;

static void test_mqtt_client_lifecycle() {
    MqttClient client;
    TEST_ASSERT_EQUAL(MqttStatus::Disconnected, client.getStatus());
    TEST_ASSERT_FALSE(client.isConnected());

    ConfigStructure cfg{};
    initDefaultConfig(cfg);
    cfg.mqttUri = "mqtt://127.0.0.1:1883";
    cfg.clientId = "TestClientESP";

    TEST_ASSERT_EQUAL(ESP_OK, client.init(cfg));
    TEST_ASSERT_EQUAL(MqttStatus::Disconnected, client.getStatus());

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, client.publish("test/topic", "hello", 0, false));

    client.disconnect();
    TEST_ASSERT_EQUAL(MqttStatus::Disconnected, client.getStatus());
}

static void test_mqtt_bridge_queue_bounds() {
    auto ctx = std::make_unique<Application>();
    auto& bridge = ctx->mqttBridge;

    const char* topic = "dali_bridge/light/000001/set";
    const char* payload = R"({"state":"ON","brightness":200})";
    TEST_ASSERT_TRUE(bridge.enqueueIncomingMessage(topic, strlen(topic), payload, strlen(payload)));

    char longTopic[150];
    memset(longTopic, 'a', sizeof(longTopic));
    longTopic[sizeof(longTopic) - 1] = '\0';
    TEST_ASSERT_FALSE(bridge.enqueueIncomingMessage(longTopic, strlen(longTopic), payload, strlen(payload)));

    auto largePayload = std::make_unique<char[]>(3072);
    memset(largePayload.get(), 'x', 3071);
    largePayload[3071] = '\0';
    TEST_ASSERT_TRUE(bridge.enqueueIncomingMessage(topic, strlen(topic), largePayload.get(), 3071));

    auto oversizedPayload = std::make_unique<char[]>(MqttIncomingMessage::MAX_PAYLOAD_LEN + 16);
    memset(oversizedPayload.get(), 'x', MqttIncomingMessage::MAX_PAYLOAD_LEN + 15);
    oversizedPayload[MqttIncomingMessage::MAX_PAYLOAD_LEN + 15] = '\0';
    TEST_ASSERT_FALSE(bridge.enqueueIncomingMessage(topic, strlen(topic), oversizedPayload.get(),
                                                    static_cast<int>(MqttIncomingMessage::MAX_PAYLOAD_LEN + 1)));

    TEST_ASSERT_FALSE(bridge.enqueueIncomingMessage(nullptr, 0, nullptr, 0));
}

static void test_ha_discovery_light_payload() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto reg = std::make_unique<DaliDeviceRegistry>(*bus);
    MqttClient client;

    auto disc = std::make_unique<HomeAssistantDiscovery>(client, *reg);

    ConfigStructure cfg{};
    initDefaultConfig(cfg);
    cfg.clientId = "TestGw";
    cfg.mqttBaseTopic = "dali_home";
    cfg.hassDiscoveryEnabled = true;

    ControlGear gear;
    gear.longAddress = 0x123456;
    gear.internalAddress = DaliInternalAddr(0, 5);
    gear.color = ColorFeatures{.supportsRgb = true, .supportsTc = true};

    disc->publishLight(gear, cfg);
    disc->publishGroup(0, 3, cfg);
    disc->publishSceneSelector(0, cfg);
    disc->publishBusFaultSensor(cfg);
}

static void test_retained_topics_publish_and_clear_contract() {
    auto app = std::make_unique<Application>();
    auto disc = std::make_unique<HomeAssistantDiscovery>(app->mqttClient, app->dali.Registry());
    MqttPublishSpy spy(app->mqttClient);

    struct Case {
        const char* clientId;
        const char* baseTopic;
        const char* haPrefix;
        uint8_t busId;
        DaliLongAddress_t longAddr;
    };

    const Case cases[] = {
        {"dali_gw1", "dali_bridge", "homeassistant", 0, 0x00000F},
        {"gw_floor2", "building/dali", "ha_custom", 1, 0x0A1B2C},
        {"c0", "d", "h", 0, 0x000000},
        {"bridge_max", "dali_home", "homeassistant", 0, 0xFFFFFF},
    };

    for (const auto& tc : cases) {
        ConfigStructure cfg{};
        initDefaultConfig(cfg);
        cfg.clientId = tc.clientId;
        cfg.mqttBaseTopic = tc.baseTopic;
        cfg.hassDiscoveryPrefix = tc.haPrefix;
        cfg.hassDiscoveryEnabled = true;

        MqttBridgeTestPeer::setBaseTopic(app->mqttBridge, tc.baseTopic);

        ControlGear gear;
        gear.longAddress = tc.longAddr;
        gear.internalAddress = DaliInternalAddr(tc.busId, 4);

        spy.clear();
        disc->publishLight(gear, cfg);
        MqttBridgeTestPeer::publishDeviceAttributes(app->mqttBridge, gear);
        MqttBridgeTestPeer::publishDeviceGroups(app->mqttBridge, gear.longAddress, GroupMask(0x03));

        TEST_ASSERT_EQUAL_UINT32(4, spy.count());
        char publishedTopics[4][PublishedMqttRecord::MAX_TOPIC]{};
        for (size_t i = 0; i < 4; ++i) {
            TEST_ASSERT_TRUE(spy.at(i).retain);
            TEST_ASSERT_EQUAL_INT(1, spy.at(i).qos);
            memcpy(publishedTopics[i], spy.at(i).topic, sizeof(publishedTopics[i]));
            publishedTopics[i][PublishedMqttRecord::MAX_TOPIC - 1] = '\0';
        }

        spy.clear();
        MqttBridge::clearRetainedDeviceTopics(app->mqttClient, cfg, gear.longAddress, tc.busId);
        TEST_ASSERT_EQUAL_UINT32(4, spy.count());

        for (size_t i = 0; i < 4; ++i) {
            const auto* cleared = spy.findByTopic(publishedTopics[i]);
            TEST_ASSERT_NOT_NULL_MESSAGE(cleared, publishedTopics[i]);
            TEST_ASSERT_EQUAL_STRING("", cleared->payload);
            TEST_ASSERT_EQUAL_INT(1, cleared->qos);
            TEST_ASSERT_TRUE(cleared->retain);
        }

        cfg.hassDiscoveryEnabled = false;
        spy.clear();
        MqttBridge::clearRetainedDeviceTopics(app->mqttClient, cfg, gear.longAddress, tc.busId);
        TEST_ASSERT_EQUAL_UINT32(2, spy.count());
        TEST_ASSERT_NOT_NULL(spy.findByTopic(publishedTopics[2]));
        TEST_ASSERT_NOT_NULL(spy.findByTopic(publishedTopics[3]));
    }
}

static void test_ha_discovery_and_naming_utils_large_names_json() {
    clearTestDaliAndNamesNvs();

    size_t entryCount = 0;
    {
        auto seedBuf = std::make_unique<char[]>(utils::MAX_NAMES_JSON_SIZE);
        size_t pos = 0;
        seedBuf[pos++] = '{';
        for (int i = 1; i <= 95; ++i) {
            char entry[48];
            const int n = snprintf(entry, sizeof(entry), "%s\"%06X\":\"DALI Light Unit %02d\"", (i > 1) ? "," : "",
                                   static_cast<unsigned>(i), i);
            if (n <= 0 || pos + static_cast<size_t>(n) + 2 > utils::MAX_NAMES_JSON_SIZE) {
                break;
            }
            memcpy(seedBuf.get() + pos, entry, static_cast<size_t>(n));
            pos += static_cast<size_t>(n);
            entryCount++;
        }
        seedBuf[pos++] = '}';
        seedBuf[pos] = '\0';
        TEST_ASSERT_TRUE(entryCount >= 80);

        const NvsHandle namesNvs(NVS_NAMES_NAMESPACE, NVS_READWRITE);
        TEST_ASSERT_TRUE(static_cast<bool>(namesNvs));
        TEST_ASSERT_EQUAL(ESP_OK, nvs_set_str(namesNvs.get(), "names_json", seedBuf.get()));
        TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(namesNvs.get()));
    }

    char nameBuf[64]{};
    TEST_ASSERT_TRUE(utils::getDeviceCustomName("000001", nameBuf, sizeof(nameBuf)));
    TEST_ASSERT_EQUAL_STRING("DALI Light Unit 01", nameBuf);
    TEST_ASSERT_TRUE(utils::getDeviceCustomName("000050", nameBuf, sizeof(nameBuf)));
    TEST_ASSERT_EQUAL_STRING("DALI Light Unit 80", nameBuf);
    TEST_ASSERT_FALSE(utils::getDeviceCustomName("FFFFFF", nameBuf, sizeof(nameBuf)));
    TEST_ASSERT_EQUAL_STRING("", nameBuf);
    TEST_ASSERT_FALSE(utils::getDeviceCustomName("", nameBuf, sizeof(nameBuf)));

    {
        JsonDocument allNames;
        TEST_ASSERT_TRUE(utils::loadDeviceNames(allNames));
        TEST_ASSERT_FALSE(allNames.overflowed());
        TEST_ASSERT_EQUAL_UINT32(entryCount, allNames.as<JsonObject>().size());
    }

    {
        const NvsHandle regNvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
        TEST_ASSERT_TRUE(static_cast<bool>(regNvs));
        AddressMapBlobItem item{};
        item.longAddress = 0x000050;
        item.internalAddress = DaliInternalAddr(0, 4).value;
        item.isInput = false;
        TEST_ASSERT_EQUAL(ESP_OK, nvs_set_blob(regNvs.get(), "addr_map", &item, sizeof(item)));
        TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(regNvs.get()));
    }

    auto app = std::make_unique<Application>();
    TEST_ASSERT_EQUAL(ESP_OK, app->dali.Registry().init());
    MqttPublishSpy spy(app->mqttClient);

    ConfigStructure cfg{};
    initDefaultConfig(cfg);
    cfg.clientId = "TestGw";
    cfg.mqttBaseTopic = "dali_home";
    cfg.hassDiscoveryEnabled = true;

    auto disc = std::make_unique<HomeAssistantDiscovery>(app->mqttClient, app->dali.Registry());
    disc->publishAll(cfg);

    TEST_ASSERT_TRUE(spy.count() >= 1);
    TEST_ASSERT_NOT_NULL(strstr(spy.at(0).payload, "DALI Light Unit 80"));

    clearTestDaliAndNamesNvs();
}

void run_mqtt_and_bridge_tests() {
    RUN_TEST(test_mqtt_client_lifecycle);
    RUN_TEST(test_mqtt_bridge_queue_bounds);
    RUN_TEST(test_ha_discovery_light_payload);
    RUN_TEST(test_retained_topics_publish_and_clear_contract);
    RUN_TEST(test_ha_discovery_and_naming_utils_large_names_json);
}