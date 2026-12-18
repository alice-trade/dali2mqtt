// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_TEST_MQTTPUBLISHSPY_HXX
#define DALIMQTT_TEST_MQTTPUBLISHSPY_HXX

#include "mqtt/MqttClient.hxx"
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace daliMQTT {

struct PublishedMqttRecord {
    static constexpr size_t MAX_TOPIC = 160;
    static constexpr size_t MAX_PAYLOAD = 1024;

    char topic[MAX_TOPIC]{};
    char payload[MAX_PAYLOAD]{};
    int qos{0};
    bool retain{false};
};

struct MqttClientTestPeer {
    inline static uint8_t s_fakeHandleTag{0};

    static esp_mqtt_client_handle_t fakeHandle() noexcept {
        return reinterpret_cast<esp_mqtt_client_handle_t>(&s_fakeHandleTag);
    }

    static void attachFakeConnected(MqttClient& client) noexcept {
        client.m_clientHandle.store(fakeHandle(), std::memory_order_release);
        client.m_status.store(MqttStatus::Connected, std::memory_order_release);
    }

    static void detachFakeConnected(MqttClient& client) noexcept {
        client.m_status.store(MqttStatus::Disconnected, std::memory_order_release);
        client.m_clientHandle.store(nullptr, std::memory_order_release);
    }
};

class MqttPublishSpy {
  public:
    static constexpr size_t MAX_RECORDS = 12;

    explicit MqttPublishSpy(MqttClient& client) noexcept;
    ~MqttPublishSpy();

    MqttPublishSpy(const MqttPublishSpy&) = delete;
    MqttPublishSpy& operator=(const MqttPublishSpy&) = delete;

    void clear() noexcept;

    [[nodiscard]] size_t count() const noexcept;
    [[nodiscard]] const PublishedMqttRecord& at(size_t idx) const noexcept;
    [[nodiscard]] const PublishedMqttRecord* findByTopic(std::string_view topic) const noexcept;

  private:
    MqttClient& m_client;
};

} // namespace daliMQTT

#endif // DALIMQTT_TEST_MQTTPUBLISHSPY_HXX