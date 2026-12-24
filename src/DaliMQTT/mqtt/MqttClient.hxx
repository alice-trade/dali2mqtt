// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_MQTTCLIENT_HXX
#define DALIMQTT_MQTTCLIENT_HXX

#include "system/ConfigStructure.hxx"
#include <atomic>
#include <esp_err.h>
#include <memory>
#include <mqtt_client.h>
#include <mutex>
#include <string_view>

namespace daliMQTT {

enum class MqttStatus : uint8_t { Disconnected, Connecting, Connected };

using MqttConnectedCallback = void (*)(void* userCtx);
using MqttDisconnectedCallback = void (*)(void* userCtx);
using MqttDataCallback = void (*)(const char* topic, int topicLen, const char* data, int dataLen, int offset,
                                  int totalLen, void* userCtx);

class MqttClient {
  public:
    MqttClient();
    ~MqttClient();

    MqttClient(const MqttClient&) = delete;
    MqttClient& operator=(const MqttClient&) = delete;

    esp_err_t init(const ConfigStructure& config);
    void connect();
    void disconnect();
    void reload(const ConfigStructure& config);

    esp_err_t publish(const char* topic, const char* payload, int qos = 0, bool retain = false);
    esp_err_t subscribe(const char* topic, int qos = 0);

    [[nodiscard]] inline MqttStatus getStatus() const noexcept;
    [[nodiscard]] inline bool isInitialized() const noexcept;
    [[nodiscard]] inline bool isConnected() const noexcept;

    inline void setConnectedCallback(MqttConnectedCallback cb, void* ctx) noexcept;
    inline void setDisconnectedCallback(MqttDisconnectedCallback cb, void* ctx) noexcept;
    inline void setDataCallback(MqttDataCallback cb, void* ctx) noexcept;

  private:
    friend struct MqttClientTestPeer;

    static void mqttEventHandler(void* handlerArgs, esp_event_base_t base, int32_t eventId, void* eventData);
    void destroyClientLocked();

    mutable std::mutex m_mutex{};
    std::unique_ptr<char[]> m_caCert{};
    std::atomic<esp_mqtt_client_handle_t> m_clientHandle{nullptr};
    std::atomic<MqttStatus> m_status{MqttStatus::Disconnected};
    std::atomic<uint32_t> m_activeOps{0};
    bool m_started{false};

    MqttConnectedCallback m_connectedCb{nullptr};
    void* m_connectedCtx{nullptr};

    MqttDisconnectedCallback m_disconnectedCb{nullptr};
    void* m_disconnectedCtx{nullptr};

    MqttDataCallback m_dataCb{nullptr};
    void* m_dataCtx{nullptr};
};

} // namespace daliMQTT

#include "mqtt/MqttClient.icc"

#endif // DALIMQTT_MQTTCLIENT_HXX