// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MqttBridgeTestPeer.hxx"
#include "MqttPublishSpy.hxx"
#include "mqtt/MqttBridge.hxx"
#include "system/Application.hxx"
#include "utils/NvsHandle.hxx"
#include <ArduinoJson.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <unity.h>

using namespace daliMQTT;

namespace {

void clearNamesNvs() {
    const NvsHandle nvs(NVS_NAMES_NAMESPACE, NVS_READWRITE);
    if (nvs) {
        nvs_erase_all(nvs.get());
        nvs_commit(nvs.get());
    }
}

bool readNamesJsonFromNvs(char* out, const size_t outCap) {
    const NvsHandle nvs(NVS_NAMES_NAMESPACE, NVS_READONLY);
    if (!nvs) {
        return false;
    }
    size_t len = outCap;
    return nvs_get_str(nvs.get(), "names_json", out, &len) == ESP_OK;
}

} // namespace

static void test_mqtt_bridge_parse_raw_frame() {
    auto parse = [](const char* jsonLiteral, const uint8_t explicitBits = 0) {
        JsonDocument doc;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(doc, jsonLiteral).code());
        return MqttBridgeTestPeer::parseRawFrame(doc["v"], explicitBits);
    };

    auto r = parse(R"({"v":"0x0A10"})");
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(16, r.bits);
    TEST_ASSERT_EQUAL_HEX32(0x0A10U, r.data);

    r = parse(R"({"v":"0Xff00"})");
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(16, r.bits);
    TEST_ASSERT_EQUAL_HEX32(0xFF00U, r.data);

    r = parse(R"({"v":"C10300"})");
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(24, r.bits);
    TEST_ASSERT_EQUAL_HEX32(0xC10300U, r.data);

    r = parse(R"({"v":"000010"})");
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(24, r.bits);
    TEST_ASSERT_EQUAL_HEX32(0x000010U, r.data);

    r = parse(R"({"v":2576})");
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(16, r.bits);
    TEST_ASSERT_EQUAL_HEX32(0x0A10U, r.data);

    r = parse(R"({"v":12649216})");
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(24, r.bits);
    TEST_ASSERT_EQUAL_HEX32(0xC10300U, r.data);

    TEST_ASSERT_FALSE(parse(R"({"v":"0x10000"})", 16).valid);
    TEST_ASSERT_FALSE(parse(R"({"v":"C10300"})", 16).valid);
    TEST_ASSERT_FALSE(parse(R"({"v":65536})", 16).valid);

    r = parse(R"({"v":"0x0A10"})", 24);
    TEST_ASSERT_TRUE(r.valid);
    TEST_ASSERT_EQUAL_UINT8(24, r.bits);
    TEST_ASSERT_FALSE(parse(R"({"v":"0x0A10"})", 8).valid);

    TEST_ASSERT_FALSE(parse(R"({"v":""})").valid);
    TEST_ASSERT_FALSE(parse(R"({"v":"0x"})").valid);
    TEST_ASSERT_FALSE(parse(R"({"v":"ZZZZ"})").valid);
    TEST_ASSERT_FALSE(parse(R"({"v":"0A10G"})").valid);
    TEST_ASSERT_FALSE(parse(R"({"v":"1234567"})").valid);
    TEST_ASSERT_FALSE(parse(R"({"v":16777216})").valid);
    TEST_ASSERT_FALSE(parse(R"({"v":null})").valid);
}

static void test_mqtt_bridge_handle_raw_tx_command() {
    auto app = std::make_unique<Application>();
    MqttPublishSpy spy(app->mqttClient);

    MqttBridgeTestPeer::handleRawTx(app->mqttBridge, "{broken");
    TEST_ASSERT_EQUAL_UINT32(0, spy.count());

    spy.clear();
    MqttBridgeTestPeer::route(app->mqttBridge, "dali_bridge/raw/tx", R"({"id":"req1","data":"NOTHEX"})");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_EQUAL_STRING("dali_bridge/raw/rx", spy.at(0).topic);
    {
        JsonDocument resp;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(resp, spy.at(0).payload).code());
        TEST_ASSERT_EQUAL_STRING("req1", resp["id"].as<const char*>());
        TEST_ASSERT_EQUAL_STRING("error", resp["status"].as<const char*>());
    }

    spy.clear();
    MqttBridgeTestPeer::handleRawTx(app->mqttBridge, R"({"id":2,"data":"0x10000","bits":16})");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_NOT_NULL(strstr(spy.at(0).payload, R"("status":"error")"));

    spy.clear();
    MqttBridgeTestPeer::handleRawTx(app->mqttBridge, R"({"id":3,"data":["BADHEX","0x0A10"]})");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_NOT_NULL(strstr(spy.at(0).payload, R"("status":"error")"));

    spy.clear();
    MqttBridgeTestPeer::route(app->mqttBridge, "other_bridge/raw/tx", R"({"id":4,"data":"0x0A10"})");
    TEST_ASSERT_EQUAL_UINT32(0, spy.count());
}

static void test_mqtt_bridge_handle_names_set_command() {
    clearNamesNvs();

    auto app = std::make_unique<Application>();
    TEST_ASSERT_EQUAL(ESP_OK, app->config.init());
    ConfigStructure cfg = *app->config.get();
    cfg.hassDiscoveryEnabled = false;
    TEST_ASSERT_EQUAL(ESP_OK, app->config.save(cfg));

    MqttPublishSpy spy(app->mqttClient);
    auto nvsBuf = std::make_unique<char[]>(3072);

    MqttBridgeTestPeer::route(app->mqttBridge, "dali_bridge/config/names/set",
                              R"({"0A1B2C":"Kitchen","00000F":"Hallway"})");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_EQUAL_STRING("dali_bridge/config/names/set/response", spy.at(0).topic);
    TEST_ASSERT_EQUAL_STRING(R"({"status":"ok"})", spy.at(0).payload);
    TEST_ASSERT_TRUE(readNamesJsonFromNvs(nvsBuf.get(), 3072));
    {
        JsonDocument doc;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(doc, nvsBuf.get()).code());
        TEST_ASSERT_EQUAL_STRING("Kitchen", doc["0A1B2C"].as<const char*>());
        TEST_ASSERT_EQUAL_STRING("Hallway", doc["00000F"].as<const char*>());
    }

    spy.clear();
    MqttBridgeTestPeer::handleNamesSet(app->mqttBridge, R"({"0A1B2C":"Main Kitchen","00000F":null,"112233":"Office"})");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_EQUAL_STRING(R"({"status":"ok"})", spy.at(0).payload);

    spy.clear();
    MqttBridgeTestPeer::handleNamesSet(app->mqttBridge, R"({"112233":""})");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_EQUAL_STRING(R"({"status":"ok"})", spy.at(0).payload);

    TEST_ASSERT_TRUE(readNamesJsonFromNvs(nvsBuf.get(), 3072));
    {
        JsonDocument doc;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(doc, nvsBuf.get()).code());
        TEST_ASSERT_EQUAL_STRING("Main Kitchen", doc["0A1B2C"].as<const char*>());
        TEST_ASSERT_TRUE(doc["00000F"].isNull());
        TEST_ASSERT_TRUE(doc["112233"].isNull());
    }

    spy.clear();
    MqttBridgeTestPeer::handleNamesSet(app->mqttBridge, "[1,2,3]");
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_EQUAL_STRING(R"({"status":"error"})", spy.at(0).payload);

    auto hugePayload = std::make_unique<char[]>(3600);
    size_t pos = 0;
    hugePayload[pos++] = '{';
    for (int i = 0; i < 100 && pos < 3400; ++i) {
        pos +=
            static_cast<size_t>(snprintf(hugePayload.get() + pos, 3600 - pos, "%s\"%06X\":\"DALI Fixture Name %03d\"",
                                         (i > 0) ? "," : "", static_cast<unsigned>(0x1000 + i), i));
    }
    hugePayload[pos++] = '}';
    hugePayload[pos] = '\0';
    TEST_ASSERT_TRUE(pos > 3072);

    spy.clear();
    MqttBridgeTestPeer::handleNamesSet(app->mqttBridge, std::string_view(hugePayload.get(), pos));
    TEST_ASSERT_EQUAL_UINT32(1, spy.count());
    TEST_ASSERT_EQUAL_STRING(R"({"status":"error"})", spy.at(0).payload);

    TEST_ASSERT_TRUE(readNamesJsonFromNvs(nvsBuf.get(), 3072));
    {
        JsonDocument doc;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(doc, nvsBuf.get()).code());
        TEST_ASSERT_EQUAL_STRING("Main Kitchen", doc["0A1B2C"].as<const char*>());
        TEST_ASSERT_TRUE(doc["001000"].isNull());
    }
    clearNamesNvs();
}

void run_mqtt_command_routing_tests() {
    RUN_TEST(test_mqtt_bridge_parse_raw_frame);
    RUN_TEST(test_mqtt_bridge_handle_raw_tx_command);
    RUN_TEST(test_mqtt_bridge_handle_names_set_command);
}