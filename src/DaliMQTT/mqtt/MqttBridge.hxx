// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_MQTTBRIDGE_HXX
#define DALIMQTT_MQTTBRIDGE_HXX

#include "dali/DaliBusEngine.hxx"
#include "dali/DaliDeviceRegistry.hxx"
#include "mqtt/HomeAssistantDiscovery.hxx"
#include "mqtt/MqttClient.hxx"
#include "mqtt/MqttMessage.hxx"
#include "network/NetworkPlatform.hxx"
#include "system/ConfigStore.hxx"
#include "system/OtaService.hxx"
#include "utils/Arena.hxx"
#include <ArduinoJson.h>
#include <cstddef>
#include <etl/string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/ringbuf.h>
#include <freertos/task.h>
#include <string_view>
#include <type_traits>

namespace daliMQTT {

class MqttBridge {
  public:
    static constexpr size_t CMD_RINGBUF_SIZE = 10240;
    static_assert(sizeof(MqttIncomingMessage) + MqttIncomingMessage::MAX_TOPIC_LEN + 1U +
                          MqttIncomingMessage::MAX_PAYLOAD_LEN + 1U <=
                      (CMD_RINGBUF_SIZE / 2U) - 8U,
                  "CMD_RINGBUF_SIZE too small for max NOSPLIT MQTT message");

    MqttBridge(MqttClient& mqtt, DaliDeviceRegistry& daliRegistry, DaliBusEngine& daliBus, ConfigStore& config,
               OtaService& ota, const NetworkPlatform& network);
    ~MqttBridge();

    MqttBridge(const MqttBridge&) = delete;
    MqttBridge& operator=(const MqttBridge&) = delete;

    esp_err_t start();
    void stop();

    void publishHomeAssistantDiscovery() const;
    bool enqueueIncomingMessage(const char* topic, int topicLen, const char* data, int dataLen) const;
    void publishTelemetry() const;
    static void clearRetainedDeviceTopics(MqttClient& mqtt, const ConfigStructure& cfg, DaliLongAddress_t longAddr,
                                          uint8_t busId);

  private:
    friend struct MqttBridgeTestPeer;

    struct ParsedRawFrame {
        uint32_t data{0};
        uint8_t bits{16};
        bool valid{false};
    };

    struct DeviceAttributesEvent {
        DaliLongAddress_t longAddress{InvalidLongAddr};
        DaliInternalAddr internalAddress{};
        uint8_t minLevel{1};
        uint8_t maxLevel{254};
        uint8_t powerOnLevel{254};
        uint8_t systemFailureLevel{254};
        std::optional<uint8_t> deviceType{};
        char gtin[17]{};
    };

    struct DaliBridgeEvent {
        enum class Kind : uint8_t { DeviceState, GroupState, InputEvent, DeviceAttributes };
        Kind kind{Kind::DeviceState};
        union {
            DeviceStateChangeEvent deviceState;
            GroupStateChangeEvent groupState;
            InputDeviceEvent inputEvent;
            DeviceAttributesEvent attributes;
        };

        DaliBridgeEvent() noexcept : kind(Kind::DeviceState), deviceState{} {}
        explicit DaliBridgeEvent(const DeviceStateChangeEvent& e) noexcept : kind(Kind::DeviceState), deviceState(e) {}
        explicit DaliBridgeEvent(const GroupStateChangeEvent& e) noexcept : kind(Kind::GroupState), groupState(e) {}
        explicit DaliBridgeEvent(const InputDeviceEvent& e) noexcept : kind(Kind::InputEvent), inputEvent(e) {}
        explicit DaliBridgeEvent(const DeviceAttributesEvent& e) noexcept
            : kind(Kind::DeviceAttributes), attributes(e) {}
    };
    static_assert(std::is_trivially_copyable_v<DaliBridgeEvent>,
                  "DaliBridgeEvent must be trivially copyable for FreeRTOS queue");
    static void onMqttConnectedBridge(void* ctx);
    static void onMqttDataReceivedBridge(const char* topic, int tLen, const char* data, int dLen, int offset,
                                         int totalLen, void* ctx);
    void handleIncomingFragment(const char* topic, int topicLen, const char* data, int dataLen, int offset,
                                int totalLen);
    void abortPendingRx() noexcept;

    static void onDaliDeviceStateChanged(const DeviceStateChangeEvent& event, void* ctx);
    static void onDaliGroupStateChanged(const GroupStateChangeEvent& event, void* ctx);
    static void onDaliInputEvent(const InputDeviceEvent& event, void* ctx);
    static void onOtaProgressChanged(const OtaProgressEvent& event, void* ctx);
    static void onRawBusFrameObserved(const DaliRawFrame& frame, uint8_t busId, void* ctx);

    static void bridgeTaskRunner(void* arg);
    void bridgeWorkerLoop();

    static void haReplayTaskRunner(void* arg);
    static void configRebootTaskRunner(void* arg);

    void startAsyncBusOperation(DaliOperationStatus opStatus, const char* taskName, const char* startStatus,
                                void (*runner)(void*)) const;

    static ParsedRawFrame parseRawFrame(JsonVariantConst v, uint8_t explicitBits) noexcept;
    void routeIncomingCommand(std::string_view topic, std::string_view payload) const;
    void handleOtaCommand(std::string_view payload) const;
    void handleLightCommand(std::string_view targetPath, std::string_view payload) const;
    void handleGroupConfigCommand(std::string_view payload) const;
    void handleGroupConfigGetCommand() const;
    void handleGroupRefreshCommand() const;
    void handleSceneCommand(std::string_view busStr, std::string_view payload) const;
    void handleRawTxCommand(std::string_view payload) const;
    void handleSyncCommand(std::string_view payload) const;
    void handleConfigGetCommand() const;
    void handleConfigSetCommand(std::string_view payload) const;
    void handleSceneConfigGetCommand(std::string_view payload) const;
    void handleSceneConfigSetCommand(std::string_view payload) const;
    void handleNamesGetCommand() const;
    void handleNamesSetCommand(std::string_view payload) const;
    void handleDeviceRemoveCommand(std::string_view payload) const;
    void replayAllCachedStates() const;
    void publishOtaStatus(OtaStatus status, uint8_t pct, const char* message, bool retain = false) const;
    void handleHomeAssistantStatus(std::string_view payload) const;

    void handleBusScanCommand() const;
    void handleBusInitializeCommand() const;
    void handleInputDeviceInitializeCommand() const;
    void publishBusSyncStatus(const char* status, const char* lastAction = nullptr) const;

    static void onDaliDeviceAttributesLoaded(const ControlGear& gear, void* ctx);
    static DeviceAttributesEvent makeDeviceAttributesEvent(const ControlGear& gear) noexcept;
    void publishDeviceAttributesInternal(const DeviceAttributesEvent& attrs) const;

    void publishDeviceGroups(DaliLongAddress_t longAddr, const GroupMask& groups) const;
    void publishAllDeviceGroups() const;
    void publishDeviceStateInternal(const DeviceStateChangeEvent& event) const;
    void publishGroupStateInternal(const GroupStateChangeEvent& event) const;
    void publishInputEventInternal(const InputDeviceEvent& event) const;
    void publishRawMonitorFrame(const DaliRawFrame& frame) const;
    MqttClient& m_mqtt;
    DaliDeviceRegistry& m_daliRegistry;
    DaliBusEngine& m_daliBus;
    QueueHandle_t m_daliEventsQueue{nullptr};
    ConfigStore& m_config;
    OtaService& m_ota;
    const NetworkPlatform& m_network;
    HomeAssistantDiscovery m_discovery;
    QueueHandle_t m_rawMonitorQueue{nullptr};

    mutable std::mutex m_arenaMutex{};
    mutable memory::StaticArena<10240> m_bridgeArena{};
    mutable std::atomic<bool> m_replayInProgress{false};
    mutable std::atomic<bool> m_initialSyncPending{false};

    etl::string<64> m_baseTopic{"dali_bridge"};
    alignas(std::max_align_t) uint8_t m_cmdRingStorage[CMD_RINGBUF_SIZE]{};
    StaticRingbuffer_t m_cmdRingStruct{};
    RingbufHandle_t m_cmdRingBuf{nullptr};
    void* m_pendingRxRaw{nullptr};
    uint16_t m_pendingRxTopicLen{0};
    uint16_t m_pendingRxTotalLen{0};
    uint16_t m_pendingRxReceived{0};
    std::atomic<TaskHandle_t> m_taskHandle{nullptr};
    std::atomic<bool> m_running{false};

    static constexpr size_t BRIDGE_TASK_STACK_SIZE = 10240 / sizeof(StackType_t);
    StackType_t m_bridgeTaskStack[BRIDGE_TASK_STACK_SIZE]{};
    StaticTask_t m_bridgeTaskBuffer{};
};

} // namespace daliMQTT

#include "mqtt/MqttBridge.icc"

#endif // DALIMQTT_MQTTBRIDGE_HXX