// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MqttPublishSpy.hxx"
#include <algorithm>
#include <cstring>

namespace daliMQTT {
namespace {

struct SpyStorage {
    PublishedMqttRecord records[MqttPublishSpy::MAX_RECORDS]{};
    size_t count{0};
};

SpyStorage g_spyStorage{};

} // namespace

MqttPublishSpy::MqttPublishSpy(MqttClient& client) noexcept : m_client(client) {
    clear();
    MqttClientTestPeer::attachFakeConnected(m_client);
}

MqttPublishSpy::~MqttPublishSpy() {
    MqttClientTestPeer::detachFakeConnected(m_client);
}

void MqttPublishSpy::clear() noexcept {
    for (auto& rec : g_spyStorage.records) {
        memset(rec.topic, 0, sizeof(rec.topic));
        memset(rec.payload, 0, sizeof(rec.payload));
        rec.qos = 0;
        rec.retain = false;
    }
    g_spyStorage.count = 0;
}

size_t MqttPublishSpy::count() const noexcept {
    return g_spyStorage.count;
}

const PublishedMqttRecord& MqttPublishSpy::at(const size_t idx) const noexcept {
    return g_spyStorage.records[idx];
}

const PublishedMqttRecord* MqttPublishSpy::findByTopic(const std::string_view topic) const noexcept {
    for (size_t i = 0; i < g_spyStorage.count; ++i) {
        if (topic == g_spyStorage.records[i].topic) {
            return &g_spyStorage.records[i];
        }
    }
    return nullptr;
}

} // namespace daliMQTT

extern "C" {

int __real_esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char* topic, const char* data, int len,
                                   int qos, int retain);

int __wrap_esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char* topic, const char* data, int len,
                                   int qos, int retain) {
    if (client == daliMQTT::MqttClientTestPeer::fakeHandle()) {
        if (daliMQTT::g_spyStorage.count < daliMQTT::MqttPublishSpy::MAX_RECORDS) {
            auto& rec = daliMQTT::g_spyStorage.records[daliMQTT::g_spyStorage.count++];
            rec = {};

            if (topic) {
                const size_t tLen = std::min(strlen(topic), daliMQTT::PublishedMqttRecord::MAX_TOPIC - 1);
                memcpy(rec.topic, topic, tLen);
                rec.topic[tLen] = '\0';
            }
            if (data && len > 0) {
                const size_t dLen = std::min(static_cast<size_t>(len), daliMQTT::PublishedMqttRecord::MAX_PAYLOAD - 1);
                memcpy(rec.payload, data, dLen);
                rec.payload[dLen] = '\0';
            }
            rec.qos = qos;
            rec.retain = (retain != 0);
        }
        return 1;
    }

    return __real_esp_mqtt_client_publish(client, topic, data, len, qos, retain);
}

} // extern "C"