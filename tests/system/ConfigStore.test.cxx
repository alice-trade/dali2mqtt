// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "system/ConfigStore.hxx"
#include "system/ConfigJson.hxx"
#include "system/SystemScheduler.hxx"
#include <cstring>
#include <unity.h>

using namespace daliMQTT;

static void test_config_store_init_and_defaults() {
    ConfigStore store;
    TEST_ASSERT_EQUAL(ESP_OK, store.init());
    TEST_ASSERT_EQUAL(ESP_OK, store.load());

    auto cfg = store.get();
    TEST_ASSERT_NOT_NULL(cfg.get());
    TEST_ASSERT_EQUAL_STRING(CONFIG_DALI2MQTT_MQTT_BASE_TOPIC, cfg->mqttBaseTopic.c_str());
    TEST_ASSERT_EQUAL_STRING(CONFIG_DALI2MQTT_WEBUI_DEFAULT_USER, cfg->httpUser.c_str());
    TEST_ASSERT_EQUAL_UINT32(CONFIG_DALI2MQTT_DALI_DEFAULT_POLL_INTERVAL_MS, cfg->daliPollIntervalMs);
    TEST_ASSERT_FALSE(cfg->clientId.empty());
}

static void test_config_store_save_and_reload() {
    ConfigStore store;
    TEST_ASSERT_EQUAL(ESP_OK, store.init());
    TEST_ASSERT_EQUAL(ESP_OK, store.load());

    ConfigStructure customCfg = *store.get();
    customCfg.wifiSsid = "TestEmbeddedSSID";
    customCfg.wifiPass = "SecretEmbeddedPass";
    customCfg.mqttUri = "mqtt://192.168.1.200:1883";
    customCfg.buses[0].enabled = false;
    customCfg.buses[0].rxPin = 21;
    customCfg.buses[0].txPin = 22;
    customCfg.daliPollIntervalMs = 45000;
    customCfg.telemetryIntervalSec = 120;
    customCfg.hassDiscoveryEnabled = true;

    TEST_ASSERT_EQUAL(ESP_OK, store.save(customCfg));

    ConfigStore reloadedStore;
    TEST_ASSERT_EQUAL(ESP_OK, reloadedStore.init());
    TEST_ASSERT_EQUAL(ESP_OK, reloadedStore.load());

    auto loaded = reloadedStore.get();
    TEST_ASSERT_EQUAL_STRING("TestEmbeddedSSID", loaded->wifiSsid.c_str());
    TEST_ASSERT_EQUAL_STRING("SecretEmbeddedPass", loaded->wifiPass.c_str());
    TEST_ASSERT_EQUAL_STRING("mqtt://192.168.1.200:1883", loaded->mqttUri.c_str());
    TEST_ASSERT_FALSE(loaded->buses[0].enabled);
    TEST_ASSERT_EQUAL_INT8(21, loaded->buses[0].rxPin);
    TEST_ASSERT_EQUAL_INT8(22, loaded->buses[0].txPin);
    TEST_ASSERT_EQUAL_UINT32(45000, loaded->daliPollIntervalMs);
    TEST_ASSERT_EQUAL_UINT32(120, loaded->telemetryIntervalSec);
    TEST_ASSERT_TRUE(loaded->hassDiscoveryEnabled);
    TEST_ASSERT_TRUE(loaded->configuredFlag);
    TEST_ASSERT_TRUE(reloadedStore.isConfigured());
}

static void test_config_store_telemetry_zero_and_clamp() {
    ConfigStore store;
    TEST_ASSERT_EQUAL(ESP_OK, store.init());
    TEST_ASSERT_EQUAL(ESP_OK, store.load());

    ConfigStructure cfg = *store.get();
    cfg.telemetryIntervalSec = 0;
    TEST_ASSERT_EQUAL(ESP_OK, store.save(cfg));
    TEST_ASSERT_EQUAL_UINT32(0, store.get()->telemetryIntervalSec);

    ConfigStore reloadedZero;
    TEST_ASSERT_EQUAL(ESP_OK, reloadedZero.init());
    TEST_ASSERT_EQUAL(ESP_OK, reloadedZero.load());
    TEST_ASSERT_EQUAL_UINT32(0, reloadedZero.get()->telemetryIntervalSec);

    cfg.telemetryIntervalSec = 5;
    TEST_ASSERT_EQUAL(ESP_OK, store.save(cfg));
    TEST_ASSERT_EQUAL_UINT32(SystemScheduler::Intervals::TELEMETRY_MIN_SEC, store.get()->telemetryIntervalSec);

    ConfigStore reloadedClamped;
    TEST_ASSERT_EQUAL(ESP_OK, reloadedClamped.init());
    TEST_ASSERT_EQUAL(ESP_OK, reloadedClamped.load());
    TEST_ASSERT_EQUAL_UINT32(SystemScheduler::Intervals::TELEMETRY_MIN_SEC,
                             reloadedClamped.get()->telemetryIntervalSec);
}

static void test_config_store_factory_reset() {
    ConfigStore store;
    TEST_ASSERT_EQUAL(ESP_OK, store.init());

    ConfigStructure customCfg = *store.get();
    customCfg.wifiSsid = "ToBeDeleted";
    TEST_ASSERT_EQUAL(ESP_OK, store.save(customCfg));

    TEST_ASSERT_EQUAL(ESP_OK, store.factoryReset());

    auto cfg = store.get();
    TEST_ASSERT_TRUE(cfg->wifiSsid.empty());
    TEST_ASSERT_EQUAL_STRING(CONFIG_DALI2MQTT_MQTT_BASE_TOPIC, cfg->mqttBaseTopic.c_str());
}

static void test_config_store_client_id_auto_gen() {
    ConfigStore store;
    TEST_ASSERT_EQUAL(ESP_OK, store.init());

    ConfigStructure customCfg = *store.get();
    customCfg.clientId.clear();
    TEST_ASSERT_EQUAL(ESP_OK, store.save(customCfg));

    ConfigStore reloaded;
    TEST_ASSERT_EQUAL(ESP_OK, reloaded.init());
    TEST_ASSERT_EQUAL(ESP_OK, reloaded.load());

    auto cfg = reloaded.get();
    TEST_ASSERT_FALSE(cfg->clientId.empty());
    TEST_ASSERT_TRUE(cfg->clientId.starts_with("dali_"));
}

static void test_config_json_telemetry_bounds() {
    ConfigStructure cfg{};
    initDefaultConfig(cfg);
    JsonDocument doc;

    doc["telemetry_interval_sec"] = 0;
    auto res = ConfigJson::apply(doc, cfg);
    TEST_ASSERT_TRUE(res.success);
    TEST_ASSERT_TRUE(res.requiresReboot);
    TEST_ASSERT_EQUAL_UINT32(0, cfg.telemetryIntervalSec);

    doc["telemetry_interval_sec"] = 3;
    res = ConfigJson::apply(doc, cfg);
    TEST_ASSERT_TRUE(res.success);
    TEST_ASSERT_TRUE(res.requiresReboot);
    TEST_ASSERT_EQUAL_UINT32(10, cfg.telemetryIntervalSec);

    doc["telemetry_interval_sec"] = 100000;
    res = ConfigJson::apply(doc, cfg);
    TEST_ASSERT_TRUE(res.success);
    TEST_ASSERT_TRUE(res.requiresReboot);
    TEST_ASSERT_EQUAL_UINT32(86400, cfg.telemetryIntervalSec);

    res = ConfigJson::apply(doc, cfg);
    TEST_ASSERT_FALSE(res.requiresReboot);
}

static void test_config_json_secret_masking_and_empty_updates() {
    ConfigStructure cfg{};
    initDefaultConfig(cfg);
    cfg.wifiSsid = "OfficeWiFi";
    cfg.wifiPass = "WifiSecret123";
    cfg.mqttPass = "MqttSecret456";
    cfg.httpPass = "HttpSecret789";
    cfg.mqttCaCert = "-----BEGIN CERTIFICATE-----\nTEST\n-----END CERTIFICATE-----";

    {
        JsonDocument masked;
        ConfigJson::serialize(cfg, masked, true);

        TEST_ASSERT_TRUE(masked["wifi_password"].isNull());
        TEST_ASSERT_TRUE(masked["mqtt_pass"].isNull());
        TEST_ASSERT_TRUE(masked["http_pass"].isNull());
        TEST_ASSERT_TRUE(masked["mqtt_ca_cert"].isNull());

        TEST_ASSERT_TRUE(masked["has_wifi_pass"].as<bool>());
        TEST_ASSERT_TRUE(masked["has_mqtt_pass"].as<bool>());
        TEST_ASSERT_TRUE(masked["has_http_pass"].as<bool>());
        TEST_ASSERT_TRUE(masked["has_mqtt_ca_cert"].as<bool>());
    }

    {
        JsonDocument unmasked;
        ConfigJson::serialize(cfg, unmasked, false);
        TEST_ASSERT_EQUAL_STRING("WifiSecret123", unmasked["wifi_password"].as<const char*>());
        TEST_ASSERT_EQUAL_STRING("MqttSecret456", unmasked["mqtt_pass"].as<const char*>());
        TEST_ASSERT_EQUAL_STRING("HttpSecret789", unmasked["http_pass"].as<const char*>());
        TEST_ASSERT_EQUAL_STRING(cfg.mqttCaCert.c_str(), unmasked["mqtt_ca_cert"].as<const char*>());
    }

    {
        JsonDocument patch;
        patch["wifi_password"] = "";
        patch["mqtt_pass"] = "";
        patch["http_pass"] = "";

        const auto res = ConfigJson::apply(patch, cfg);
        TEST_ASSERT_TRUE(res.success);
        TEST_ASSERT_FALSE(res.requiresReboot);
        TEST_ASSERT_EQUAL_STRING("WifiSecret123", cfg.wifiPass.c_str());
        TEST_ASSERT_EQUAL_STRING("MqttSecret456", cfg.mqttPass.c_str());
        TEST_ASSERT_EQUAL_STRING("HttpSecret789", cfg.httpPass.c_str());
    }

    {
        JsonDocument clearCert;
        clearCert["mqtt_ca_cert"] = "";
        const auto res = ConfigJson::apply(clearCert, cfg);
        TEST_ASSERT_TRUE(res.success);
        TEST_ASSERT_TRUE(res.requiresReboot);
        TEST_ASSERT_TRUE(cfg.mqttCaCert.empty());

        const auto resAgain = ConfigJson::apply(clearCert, cfg);
        TEST_ASSERT_TRUE(resAgain.success);
        TEST_ASSERT_FALSE(resAgain.requiresReboot);
    }
}

static void test_config_json_overflow_rejection_and_reboot_matrix() {
    ConfigStructure cfg{};
    initDefaultConfig(cfg);
    cfg.wifiSsid = "OriginalSSID";
    cfg.mqttUri = "mqtt://192.168.1.10:1883";
    cfg.httpUser = "admin";
    cfg.httpPass = "admin";
    cfg.buses[0] = {.enabled = true, .rxPin = 5, .txPin = 14};
    cfg.rawMonitorEnabled = false;
    cfg.daliPollIntervalMs = 300000;

    {
        char tooLongSsid[34];
        memset(tooLongSsid, 'S', 33);
        tooLongSsid[33] = '\0';

        JsonDocument doc;
        doc["wifi_ssid"] = tooLongSsid;
        const auto res = ConfigJson::apply(doc, cfg);
        TEST_ASSERT_FALSE(res.success);
        TEST_ASSERT_EQUAL_STRING("wifi_ssid", res.errorMessage);
        TEST_ASSERT_EQUAL_STRING("OriginalSSID", cfg.wifiSsid.c_str());
    }
    {
        char tooLongUri[130];
        memset(tooLongUri, 'U', 129);
        tooLongUri[129] = '\0';

        JsonDocument doc;
        doc["mqtt_uri"] = tooLongUri;
        const auto res = ConfigJson::apply(doc, cfg);
        TEST_ASSERT_FALSE(res.success);
        TEST_ASSERT_EQUAL_STRING("mqtt_uri", res.errorMessage);
        TEST_ASSERT_EQUAL_STRING("mqtt://192.168.1.10:1883", cfg.mqttUri.c_str());
    }

    {
        JsonDocument doc;
        doc["http_user"] = "operator";
        doc["http_pass"] = "new_secret_pass";
        doc["dali_poll_interval_ms"] = 60000;

        const auto res = ConfigJson::apply(doc, cfg);
        TEST_ASSERT_TRUE(res.success);
        TEST_ASSERT_FALSE(res.requiresReboot);
        TEST_ASSERT_EQUAL_STRING("operator", cfg.httpUser.c_str());
        TEST_ASSERT_EQUAL_STRING("new_secret_pass", cfg.httpPass.c_str());
        TEST_ASSERT_EQUAL_UINT32(60000, cfg.daliPollIntervalMs);
    }

    auto checkTriggersRebootOnce = [&](const JsonDocument& doc) {
        const auto first = ConfigJson::apply(doc, cfg);
        TEST_ASSERT_TRUE(first.success);
        TEST_ASSERT_TRUE(first.requiresReboot);

        const auto second = ConfigJson::apply(doc, cfg);
        TEST_ASSERT_TRUE(second.success);
        TEST_ASSERT_FALSE(second.requiresReboot);
    };

    {
        JsonDocument doc;
        doc["mqtt_uri"] = "mqtts://broker.local:8883";
        checkTriggersRebootOnce(doc);
    }
    {
        JsonDocument doc;
        auto arr = doc["buses"].to<JsonArray>();
        auto b0 = arr.add<JsonObject>();
        b0["rx_pin"] = 16;
        checkTriggersRebootOnce(doc);
        TEST_ASSERT_EQUAL_INT8(16, cfg.buses[0].rxPin);
    }
    {
        JsonDocument doc;
        doc["raw_monitor_enabled"] = true;
        checkTriggersRebootOnce(doc);
        TEST_ASSERT_TRUE(cfg.rawMonitorEnabled);
    }
}

void run_config_store_tests() {
    RUN_TEST(test_config_store_init_and_defaults);
    RUN_TEST(test_config_store_save_and_reload);
    RUN_TEST(test_config_store_telemetry_zero_and_clamp);
    RUN_TEST(test_config_store_factory_reset);
    RUN_TEST(test_config_store_client_id_auto_gen);
    RUN_TEST(test_config_json_telemetry_bounds);
    RUN_TEST(test_config_json_secret_masking_and_empty_updates);
    RUN_TEST(test_config_json_overflow_rejection_and_reboot_matrix);
}