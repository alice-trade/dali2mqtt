// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "system/ConfigStore.hxx"

#include "network/NetworkPlatform.hxx"
#include "system/SystemScheduler.hxx"
#include "utils/NvsHandle.hxx"
#include <esp_log.h>
#include <esp_mac.h>
#include <nvs_flash.h>
#include <cstring>

namespace daliMQTT {

static constexpr char TAG[] = "ConfigStore";

esp_err_t ConfigStore::init() {
    if (m_initialized)
        return ESP_OK;

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition truncated/new version, erasing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "NVS Flash Init failed");

    m_initialized = true;
    return ESP_OK;
}

void ConfigStore::generateDefaultClientId(ConfigStructure& cfg) {
    if (cfg.clientId.empty()) {
        uint8_t mac[6]{0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        char cidBuf[32];
        snprintf(cidBuf, sizeof(cidBuf), "dali_%02x%02x%02x", mac[3], mac[4], mac[5]);
        cfg.clientId = cidBuf;
    }
}

esp_err_t ConfigStore::load() {
    std::lock_guard<std::mutex> lock(m_mutex);
    const NvsHandle nvs(NVS_CONFIG_NAMESPACE, NVS_READONLY);
    const auto cfg = makeDefaultConfigStorage();

    if (nvs) {
        auto readStr = [&]<typename T0>(const char* key, T0& dest) {
            using TargetType = std::remove_reference_t<T0>;
            constexpr size_t capacity = TargetType::MAX_SIZE;

            char buf[capacity + 1];
            size_t len = sizeof(buf);
            const esp_err_t err = nvs_get_str(nvs.get(), key, buf, &len);

            if (err == ESP_OK && len > 1) {
                dest = buf;
            } else if (err == ESP_ERR_NVS_INVALID_LENGTH) {
                ESP_LOGW(TAG, "NVS key '%s' value exceeds capacity (%zu bytes), skipping invalid entry.", key,
                         capacity);
            }
        };

        readStr("wifi_ssid", cfg->wifiSsid);
        readStr("wifi_pass", cfg->wifiPass);
        readStr("mqtt_uri", cfg->mqttUri);
        readStr("mqtt_user", cfg->mqttUser);
        readStr("mqtt_pass", cfg->mqttPass);
        readStr("mqtt_base", cfg->mqttBaseTopic);
        readStr("client_id", cfg->clientId);
        readStr("http_domain", cfg->httpDomain);
        readStr("http_user", cfg->httpUser);
        readStr("http_pass", cfg->httpPass);
        readStr("syslog_srv", cfg->syslogServer);
        readStr("ha_prefix", cfg->hassDiscoveryPrefix);

        size_t certSize = 0;
        if (nvs_get_str(nvs.get(), "mqtt_cert", nullptr, &certSize) == ESP_OK && certSize > 1) {
            if (certSize <= cfg->mqttCaCert.max_size() + 1) {
                auto certBuf = std::make_shared<char[]>(certSize);
                if (nvs_get_str(nvs.get(), "mqtt_cert", certBuf.get(), &certSize) == ESP_OK) {
                    certBuf[certSize - 1] = '\0';
                    const size_t certLen = std::strlen(certBuf.get());
                    cfg->mqttCaCert.adopt(std::move(certBuf), certLen);
                }
            } else {
                ESP_LOGW(TAG, "mqtt_cert in NVS exceeds max buffer (%zu bytes), skipped.", certSize);
            }
        }

        uint8_t flagU8 = 0;
        if (nvs_get_u8(nvs.get(), "configured", &flagU8) == ESP_OK)
            cfg->configuredFlag = (flagU8 == 1);
        if (cfg->configuredFlag && (!NetworkPlatform::isConfigured(*cfg) || !cfg->isMqttConfigured())) {
            ESP_LOGW(TAG, "Configured flag was TRUE, but Wi-Fi SSID or MQTT URI is empty! Invalidating state.");
            cfg->configuredFlag = false;
        }
        if (nvs_get_u8(nvs.get(), "hass_disc", &flagU8) == ESP_OK)
            cfg->hassDiscoveryEnabled = (flagU8 == 1);
        if (nvs_get_u8(nvs.get(), "syslog_en", &flagU8) == ESP_OK)
            cfg->syslogEnabled = (flagU8 == 1);
        if (nvs_get_u8(nvs.get(), "raw_mon", &flagU8) == ESP_OK)
            cfg->rawMonitorEnabled = (flagU8 == 1);

        uint32_t pollMs = 0;
        if (nvs_get_u32(nvs.get(), "dali_poll", &pollMs) == ESP_OK && pollMs >= 500) {
            cfg->daliPollIntervalMs = pollMs;
        }

        uint32_t telemSec = 0;
        if (nvs_get_u32(nvs.get(), "telem_sec", &telemSec) == ESP_OK) {
            cfg->telemetryIntervalSec = SystemScheduler::normalizeTelemetryIntervalSec(telemSec);
        }
        if (nvs_get_u8(nvs.get(), "b0_en", &flagU8) == ESP_OK)
            cfg->buses[0].enabled = (flagU8 == 1);
        nvs_get_i8(nvs.get(), "b0_rx", &cfg->buses[0].rxPin);
        nvs_get_i8(nvs.get(), "b0_tx", &cfg->buses[0].txPin);
        if (nvs_get_u8(nvs.get(), "b0_inv_rx", &flagU8) == ESP_OK)
            cfg->buses[0].invertRx = (flagU8 == 1);
        if (nvs_get_u8(nvs.get(), "b0_inv_tx", &flagU8) == ESP_OK)
            cfg->buses[0].invertTx = (flagU8 == 1);
    }

    generateDefaultClientId(*cfg);
    m_config = cfg;

    ESP_LOGI(TAG, "Configuration loaded (Mode: %s, Base Topic: '%s')",
             cfg->isFullyConfigured() ? "NORMAL" : "PROVISIONING", cfg->mqttBaseTopic.c_str());

    return ESP_OK;
}

esp_err_t ConfigStore::save(const ConfigStructure& newConfig) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const NvsHandle nvs(NVS_CONFIG_NAMESPACE, NVS_READWRITE);
    if (!nvs)
        return ESP_FAIL;

    auto writeStr = [&](const char* key, const auto& src) {
        if (!src.empty()) {
            nvs_set_str(nvs.get(), key, src.c_str());
        } else {
            nvs_erase_key(nvs.get(), key);
        }
    };

    writeStr("wifi_ssid", newConfig.wifiSsid);
    writeStr("wifi_pass", newConfig.wifiPass);
    writeStr("mqtt_uri", newConfig.mqttUri);
    writeStr("mqtt_user", newConfig.mqttUser);
    writeStr("mqtt_pass", newConfig.mqttPass);
    writeStr("mqtt_base", newConfig.mqttBaseTopic);
    writeStr("mqtt_cert", newConfig.mqttCaCert);
    writeStr("client_id", newConfig.clientId);
    writeStr("http_domain", newConfig.httpDomain);
    writeStr("http_user", newConfig.httpUser);
    writeStr("http_pass", newConfig.httpPass);
    writeStr("syslog_srv", newConfig.syslogServer);
    writeStr("ha_prefix", newConfig.hassDiscoveryPrefix);

    const bool isComplete = NetworkPlatform::isConfigured(newConfig) && newConfig.isMqttConfigured();
    nvs_set_u8(nvs.get(), "configured", isComplete ? 1 : 0);
    nvs_set_u8(nvs.get(), "hass_disc", newConfig.hassDiscoveryEnabled ? 1 : 0);
    nvs_set_u8(nvs.get(), "syslog_en", newConfig.syslogEnabled ? 1 : 0);
    nvs_set_u8(nvs.get(), "raw_mon", newConfig.rawMonitorEnabled ? 1 : 0);

    const uint32_t normTelemSec = SystemScheduler::normalizeTelemetryIntervalSec(newConfig.telemetryIntervalSec);
    nvs_set_u32(nvs.get(), "dali_poll", newConfig.daliPollIntervalMs);
    nvs_set_u32(nvs.get(), "telem_sec", normTelemSec);

    nvs_set_u8(nvs.get(), "b0_en", newConfig.buses[0].enabled ? 1 : 0);
    nvs_set_i8(nvs.get(), "b0_rx", newConfig.buses[0].rxPin);
    nvs_set_i8(nvs.get(), "b0_tx", newConfig.buses[0].txPin);
    nvs_set_u8(nvs.get(), "b0_inv_rx", newConfig.buses[0].invertRx ? 1 : 0);
    nvs_set_u8(nvs.get(), "b0_inv_tx", newConfig.buses[0].invertTx ? 1 : 0);

    const esp_err_t err = nvs_commit(nvs.get());
    if (err == ESP_OK) {
        const auto updated = std::make_shared<ConfigStructure>(newConfig);
        updated->telemetryIntervalSec = normTelemSec;
        updated->configuredFlag = isComplete;
        m_config = updated;
        ESP_LOGI(TAG, "Configuration successfully saved to NVS");
    }
    return err;
}

esp_err_t ConfigStore::factoryReset() {
    std::lock_guard<std::mutex> lock(m_mutex);
    const NvsHandle nvs(NVS_CONFIG_NAMESPACE, NVS_READWRITE);
    if (!nvs)
        return ESP_FAIL;

    nvs_erase_all(nvs.get());
    const esp_err_t err = nvs_commit(nvs.get());

    {
        const NvsHandle namesNvs(NVS_NAMES_NAMESPACE, NVS_READWRITE);
        if (namesNvs) {
            nvs_erase_all(namesNvs.get());
            nvs_commit(namesNvs.get());
        }
    }
    {
        const NvsHandle regNvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
        if (regNvs) {
            nvs_erase_all(regNvs.get());
            nvs_commit(regNvs.get());
            ESP_LOGI(TAG, "DALI device registry namespace ('%s') erased.", NVS_DALI_NAMESPACE);
        }
    }

    if (err == ESP_OK) {
        m_config = makeDefaultConfigStorage();
        ESP_LOGW(TAG, "NVS erased. Configuration reset to defaults.");
    }
    return err;
}

} // namespace daliMQTT