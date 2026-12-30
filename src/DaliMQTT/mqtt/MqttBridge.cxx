// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mqtt/MqttBridge.hxx"

#include "system/BuildInfo.hxx"
#include "system/ConfigJson.hxx"
#include "utils/DaliLongAddrConversions.hxx"
#include "utils/DaliNamingUtils.hxx"
#include "utils/DaliSensorMath.hxx"
#include "utils/JsonArenaAllocator.hxx"
#include "utils/NvsHandle.hxx"
#include <ArduinoJson.h>
#include <charconv>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <memory>

namespace daliMQTT {

static constexpr char TAG[] = "MqttBridge";

namespace {

constexpr const char* colorModeToString(const DaliColorMode mode) noexcept {
    switch (mode) {
    case DaliColorMode::Tc:
        return "color_temp";
    case DaliColorMode::Rgb:
        return "rgb";
    case DaliColorMode::Rgbw:
        return "rgbw";
    default:
        return nullptr;
    }
}

void appendColorState(JsonDocument& doc, const DaliColorMode mode, const std::optional<uint16_t>& colorTemp,
                      const std::optional<DaliRGB>& rgb) {
    if (const char* cm = colorModeToString(mode)) {
        doc["color_mode"] = cm;
    }

    if (mode == DaliColorMode::Tc && colorTemp.has_value()) {
        doc["color_temp"] = *colorTemp;
    } else if ((mode == DaliColorMode::Rgb || mode == DaliColorMode::Rgbw) && rgb.has_value()) {
        const auto c = doc["color"].to<JsonObject>();
        c["r"] = rgb->r;
        c["g"] = rgb->g;
        c["b"] = rgb->b;
        if (mode == DaliColorMode::Rgbw) {
            c["w"] = rgb->w.value_or(0);
        }
    } else if (mode == DaliColorMode::Unknown) {
        if (colorTemp.has_value())
            doc["color_temp"] = *colorTemp;
        if (rgb.has_value()) {
            const auto c = doc["color"].to<JsonObject>();
            c["r"] = rgb->r;
            c["g"] = rgb->g;
            c["b"] = rgb->b;
            if (rgb->w.has_value())
                c["w"] = *rgb->w;
        }
    }
}

} // namespace

MqttBridge::MqttBridge(MqttClient& mqtt, DaliDeviceRegistry& daliRegistry, DaliBusEngine& daliBus, ConfigStore& config,
                       OtaService& ota, const NetworkPlatform& network)
    : m_mqtt(mqtt), m_daliRegistry(daliRegistry), m_daliBus(daliBus), m_config(config), m_ota(ota), m_network(network),
      m_discovery(m_mqtt, m_daliRegistry) {
    m_cmdRingBuf = xRingbufferCreateStatic(CMD_RINGBUF_SIZE, RINGBUF_TYPE_NOSPLIT, m_cmdRingStorage, &m_cmdRingStruct);
    m_daliEventsQueue = xQueueCreate(32, sizeof(DaliBridgeEvent));
}

MqttBridge::~MqttBridge() {
    stop();
    if (m_cmdRingBuf) {
        vRingbufferDelete(m_cmdRingBuf);
    }
    if (m_daliEventsQueue)
        vQueueDelete(m_daliEventsQueue);
    if (m_rawMonitorQueue)
        vQueueDelete(m_rawMonitorQueue);
}

esp_err_t MqttBridge::start() {
    if (m_running.load(std::memory_order_acquire)) {
        return ESP_OK;
    }

    const auto cfg = m_config.get();
    m_baseTopic = cfg->mqttBaseTopic;

    m_daliRegistry.setDeviceStateCallback(&onDaliDeviceStateChanged, this);
    m_daliRegistry.setGroupStateCallback(&onDaliGroupStateChanged, this);
    m_daliRegistry.setInputEventCallback(&onDaliInputEvent, this);
    m_daliRegistry.setDeviceAttributesCallback(&onDaliDeviceAttributesLoaded, this);
    if (cfg->rawMonitorEnabled) {
        if (!m_rawMonitorQueue) {
            m_rawMonitorQueue = xQueueCreate(16, sizeof(DaliRawFrame));
        }
        m_daliBus.setRawSnifferCallback(&onRawBusFrameObserved, this);
    }

    abortPendingRx();
    m_haReplayAtUs = 0;
    m_ota.setProgressCallback(&onOtaProgressChanged, this);
    m_mqtt.setConnectedCallback(&onMqttConnectedBridge, this);
    m_mqtt.setDataCallback(&onMqttDataReceivedBridge, this);

    if (m_taskHandle.load(std::memory_order_acquire) == nullptr) {
        m_running.store(true, std::memory_order_release);
        TaskHandle_t handle = xTaskCreateStatic(bridgeTaskRunner, "mqtt_bridge_task", BRIDGE_TASK_STACK_SIZE, this, 6,
                                                m_bridgeTaskStack, &m_bridgeTaskBuffer);
        if (!handle) {
            m_running.store(false, std::memory_order_release);
            ESP_LOGE(TAG, "Failed to start bridge worker task");
            return ESP_ERR_NO_MEM;
        }
        m_taskHandle.store(handle, std::memory_order_release);
    }

    ESP_LOGI(TAG, "MQTT Bridge initialized (Base Topic: %s)", m_baseTopic.c_str());
    return ESP_OK;
}

void MqttBridge::stop() {
    if (!m_running.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    m_daliBus.setRawSnifferCallback(nullptr, nullptr);
    m_daliRegistry.setDeviceStateCallback(nullptr, nullptr);
    m_daliRegistry.setGroupStateCallback(nullptr, nullptr);
    m_daliRegistry.setInputEventCallback(nullptr, nullptr);
    m_daliRegistry.setDeviceAttributesCallback(nullptr, nullptr);
    m_mqtt.setConnectedCallback(nullptr, nullptr);
    m_mqtt.setDataCallback(nullptr, nullptr);
    m_ota.setProgressCallback(nullptr, nullptr);

    for (int i = 0; i < 50 && m_taskHandle.load(std::memory_order_acquire) != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (TaskHandle_t task = m_taskHandle.exchange(nullptr, std::memory_order_acq_rel)) {
        vTaskDelete(task);
    }
    m_haReplayAtUs = 0;
}

void MqttBridge::publishHomeAssistantDiscovery() const {
    const auto cfg = m_config.get();
    m_discovery.publishAll(*cfg);
}

void MqttBridge::onMqttConnectedBridge(void* ctx) {
    auto* self = static_cast<MqttBridge*>(ctx);
    const auto cfg = self->m_config.get();
    self->abortPendingRx();

    char avTopic[128];
    snprintf(avTopic, sizeof(avTopic), "%s%s", self->m_baseTopic.c_str(), CONFIG_DALI2MQTT_MQTT_AVAILABILITY_TOPIC);
    self->m_mqtt.publish(avTopic, CONFIG_DALI2MQTT_MQTT_PAYLOAD_ONLINE, 1, true);

    char metaTopic[128];

    snprintf(metaTopic, sizeof(metaTopic), "%s/version", self->m_baseTopic.c_str());
    self->m_mqtt.publish(metaTopic, DALIMQTT_VERSION, 0, true);

    snprintf(metaTopic, sizeof(metaTopic), "%s/build_time", self->m_baseTopic.c_str());
    self->m_mqtt.publish(metaTopic, build::CONFIGURED_TIMESTAMP, 0, true);

    snprintf(metaTopic, sizeof(metaTopic), "%s/ip_addr", self->m_baseTopic.c_str());
    self->m_mqtt.publish(metaTopic, self->m_network.getIpAddress().c_str(), 0, true);

    static constexpr const char* kSubSuffixes[] = {
        "/raw/tx",
        "/light/+/set",
        "/light/broadcast/set",
        "/light/bus/+/short/+/set",
        "/light/bus/+/group/+/set",
        "/scene/bus/+/set",
        "/cmd/sync",
        "/cmd/query",
        "/config/get",
        "/config/set",
        "/config/group/set",
        "/config/group/get",
        "/config/group/refresh",
        "/config/scene/get",
        "/config/scene/set",
        "/config/names/get",
        "/config/names/set",
        "/config/device/remove",
        "/config/bus/scan",
        "/config/bus/initialize",
        "/config/input_device/initialize",
        "/config/discovery/publish",
        "/ota/update",
    };

    char topicBuf[128];
    for (const char* suffix : kSubSuffixes) {
        snprintf(topicBuf, sizeof(topicBuf), "%s%s", self->m_baseTopic.c_str(), suffix);
        self->m_mqtt.subscribe(topicBuf);
    }

    const auto otaSnap = self->m_ota.getSnapshot();
    const bool retain = (otaSnap.status == OtaStatus::Idle || otaSnap.status == OtaStatus::Success);
    const char* msg = (otaSnap.status == OtaStatus::Failed) ? otaSnap.lastError.c_str() : "";
    self->publishOtaStatus(otaSnap.status, otaSnap.percentage, msg, retain);

    if (cfg->hassDiscoveryEnabled) {
        char haStatusTopic[64];
        snprintf(haStatusTopic, sizeof(haStatusTopic), "%s/status", cfg->hassDiscoveryPrefix.c_str());
        self->m_mqtt.subscribe(haStatusTopic);
    }

    self->m_initialSyncPending.store(true, std::memory_order_release);
}

void MqttBridge::abortPendingRx() noexcept {
    if (!m_pendingRxRaw) {
        return;
    }
    constexpr MqttIncomingMessage emptyHdr{};
    memcpy(m_pendingRxRaw, &emptyHdr, sizeof(emptyHdr));
    xRingbufferSendComplete(m_cmdRingBuf, m_pendingRxRaw);
    m_pendingRxRaw = nullptr;
    m_pendingRxTopicLen = 0;
    m_pendingRxTotalLen = 0;
    m_pendingRxReceived = 0;
}

void MqttBridge::handleIncomingFragment(const char* topic, const int topicLen, const char* data, const int dataLen,
                                        const int offset, const int totalLen) {
    const bool isContinuation = (offset > 0) || (topicLen == 0);
    if (!m_pendingRxRaw && isContinuation) {
        return;
    }

    if (!isContinuation && offset == 0 && dataLen == totalLen) {
        abortPendingRx();
        enqueueIncomingMessage(topic, topicLen, data, dataLen);
        return;
    }

    if (!isContinuation) {
        abortPendingRx();
        if (!m_cmdRingBuf || !topic || topicLen <= 0 ||
            topicLen > static_cast<int>(MqttIncomingMessage::MAX_TOPIC_LEN) || offset != 0 || totalLen <= 0 ||
            totalLen > static_cast<int>(MqttIncomingMessage::MAX_PAYLOAD_LEN) || dataLen < 0 || dataLen > totalLen ||
            (dataLen > 0 && !data)) {
            ESP_LOGW(TAG, "Dropped oversized or invalid fragmented MQTT message (topic=%d, total=%d bytes)", topicLen,
                     totalLen);
            return;
        }

        const size_t totalBytes =
            sizeof(MqttIncomingMessage) + static_cast<size_t>(topicLen) + 1U + static_cast<size_t>(totalLen) + 1U;
        void* raw = nullptr;
        if (xRingbufferSendAcquire(m_cmdRingBuf, &raw, totalBytes, pdMS_TO_TICKS(100)) != pdTRUE || !raw) {
            ESP_LOGW(TAG, "Command ringbuf full, dropped fragmented MQTT message (%d bytes)", totalLen);
            return;
        }

        auto* topicDst = static_cast<char*>(raw) + sizeof(MqttIncomingMessage);
        memcpy(topicDst, topic, static_cast<size_t>(topicLen));
        topicDst[topicLen] = '\0';

        m_pendingRxRaw = raw;
        m_pendingRxTopicLen = static_cast<uint16_t>(topicLen);
        m_pendingRxTotalLen = static_cast<uint16_t>(totalLen);
        m_pendingRxReceived = 0;
    }

    if (!m_pendingRxRaw || totalLen != static_cast<int>(m_pendingRxTotalLen) ||
        offset != static_cast<int>(m_pendingRxReceived) || dataLen < 0 || dataLen > totalLen - offset ||
        (dataLen > 0 && !data)) {
        ESP_LOGW(TAG, "Malformed MQTT fragment (offset=%d, len=%d, expected=%u/%u)", offset, dataLen,
                 static_cast<unsigned>(m_pendingRxReceived), static_cast<unsigned>(m_pendingRxTotalLen));
        abortPendingRx();
        return;
    }

    auto* payloadDst = static_cast<char*>(m_pendingRxRaw) + sizeof(MqttIncomingMessage) + m_pendingRxTopicLen + 1U;
    if (dataLen > 0) {
        memcpy(payloadDst + offset, data, static_cast<size_t>(dataLen));
        m_pendingRxReceived = static_cast<uint16_t>(m_pendingRxReceived + dataLen);
    }

    if (m_pendingRxReceived == m_pendingRxTotalLen) {
        payloadDst[m_pendingRxTotalLen] = '\0';
        const MqttIncomingMessage hdr{.topicLen = m_pendingRxTopicLen, .payloadLen = m_pendingRxTotalLen};
        memcpy(m_pendingRxRaw, &hdr, sizeof(hdr));
        xRingbufferSendComplete(m_cmdRingBuf, m_pendingRxRaw);
        m_pendingRxRaw = nullptr;
        m_pendingRxTopicLen = 0;
        m_pendingRxTotalLen = 0;
        m_pendingRxReceived = 0;
    }
}

void MqttBridge::onMqttDataReceivedBridge(const char* topic, const int tLen, const char* data, const int dLen,
                                          const int offset, const int totalLen, void* ctx) {
    auto* self = static_cast<MqttBridge*>(ctx);
    self->handleIncomingFragment(topic, tLen, data, dLen, offset, totalLen);
}

void MqttBridge::onDaliDeviceStateChanged(const DeviceStateChangeEvent& event, void* ctx) {
    const auto* self = static_cast<MqttBridge*>(ctx);
    if (self->m_daliEventsQueue) {
        const DaliBridgeEvent qEv(event);
        xQueueSend(self->m_daliEventsQueue, &qEv, 0);
    }
}

void MqttBridge::onRawBusFrameObserved(const DaliRawFrame& frame, uint8_t, void* ctx) {
    auto* self = static_cast<MqttBridge*>(ctx);
    if (self->m_rawMonitorQueue && self->m_mqtt.isConnected()) {
        xQueueSend(self->m_rawMonitorQueue, &frame, 0);
    }
}

void MqttBridge::publishDeviceStateInternal(const DeviceStateChangeEvent& event) const {
    if (!m_mqtt.isConnected())
        return;

    const auto addrStr = utils::longAddressToString(event.longAddress);

    char topic[128];
    snprintf(topic, sizeof(topic), "%s/light/%s/state", m_baseTopic.c_str(), addrStr.data());

    JsonDocument doc;
    doc["state"] = (event.level > 0) ? "ON" : "OFF";
    doc["brightness"] = event.level;
    doc["status_byte"] = event.statusByte;
    doc["available"] = event.available;
    doc["lamp_failure"] = (event.statusByte & 0x02) != 0;
    doc["gear_failure"] = (event.statusByte & 0x01) != 0;

    appendColorState(doc, event.colorMode, event.colorTemp, event.rgb);

    char payload[320];
    serializeJson(doc, payload, sizeof(payload));
    m_mqtt.publish(topic, payload, 0, false);
}

void MqttBridge::onDaliGroupStateChanged(const GroupStateChangeEvent& event, void* ctx) {
    const auto* self = static_cast<MqttBridge*>(ctx);
    if (self->m_daliEventsQueue) {
        const DaliBridgeEvent qEv(event);
        xQueueSend(self->m_daliEventsQueue, &qEv, 0);
    }
}

void MqttBridge::publishGroupStateInternal(const GroupStateChangeEvent& event) const {
    if (!m_mqtt.isConnected())
        return;

    char topic[128];
    snprintf(topic, sizeof(topic), "%s/light/bus/%d/group/%d/state", m_baseTopic.c_str(), event.busId, event.groupId);

    JsonDocument doc;
    doc["state"] = (event.level > 0) ? "ON" : "OFF";
    doc["brightness"] = event.level;

    appendColorState(doc, event.colorMode, event.colorTemp, event.rgb);

    char payload[320];
    serializeJson(doc, payload, sizeof(payload));
    m_mqtt.publish(topic, payload, 0, false);
}

void MqttBridge::onOtaProgressChanged(const OtaProgressEvent& event, void* ctx) {
    const auto* self = static_cast<MqttBridge*>(ctx);
    const bool retain = (event.status == OtaStatus::Success || event.status == OtaStatus::Idle);
    self->publishOtaStatus(event.status, event.percentage, event.stepDescription, retain);
}

void MqttBridge::replayAllCachedStates() const {
    ESP_LOGI(TAG, "Replaying cached states from RAM to MQTT...");

    const size_t devCount = m_daliRegistry.getDeviceCount();
    for (size_t i = 0; i < devCount; ++i) {
        const auto devOpt = m_daliRegistry.getDeviceAt(i);
        if (!devOpt)
            break;
        if (const auto* gear = etl::get_if<ControlGear>(&(*devOpt))) {
            DeviceStateChangeEvent ev{.longAddress = gear->longAddress,
                                      .internalAddress = gear->internalAddress,
                                      .level = gear->currentLevel,
                                      .statusByte = gear->statusByte,
                                      .available = gear->available};
            if (gear->color.has_value()) {
                ev.colorTemp = gear->color->currentTc;
                ev.rgb = gear->color->currentRgb;
                ev.colorMode = gear->color->activeMode;
            }
            publishDeviceStateInternal(ev);
            if (gear->staticDataLoaded) {
                publishDeviceAttributesInternal(makeDeviceAttributesEvent(*gear));
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }

    for (uint8_t busId = 0; busId < DaliDeviceRegistry::BusCount; ++busId) {
        for (uint8_t g = 0; g < 16; ++g) {
            DaliGroupState gState = m_daliRegistry.getGroupState(busId, g);
            GroupStateChangeEvent ev{.busId = busId,
                                     .groupId = g,
                                     .level = gState.currentLevel,
                                     .colorTemp = gState.colorTemp,
                                     .rgb = gState.rgb,
                                     .colorMode = gState.colorMode};
            publishGroupStateInternal(ev);

            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
    publishAllDeviceGroups();
    ESP_LOGI(TAG, "Replay complete.");
}

void MqttBridge::onDaliInputEvent(const InputDeviceEvent& event, void* ctx) {
    const auto* self = static_cast<MqttBridge*>(ctx);
    if (self->m_daliEventsQueue) {
        const DaliBridgeEvent qEv(event);
        xQueueSend(self->m_daliEventsQueue, &qEv, 0);
    }
}

void MqttBridge::publishInputEventInternal(const InputDeviceEvent& event) const {
    if (!m_mqtt.isConnected())
        return;

    const char* typeStr = nullptr;
    char addrStr[24]{};

    switch (event.addressType) {
    case InputAddressType::Short:
        if (event.longAddress != InvalidLongAddr) {
            typeStr = "long";
            const auto la = utils::longAddressToString(event.longAddress);
            snprintf(addrStr, sizeof(addrStr), "%s", la.data());
        } else {
            typeStr = "short";
            snprintf(addrStr, sizeof(addrStr), "%u", static_cast<unsigned>(event.shortAddress));
        }
        break;

    case InputAddressType::Group:
        typeStr = "group";
        snprintf(addrStr, sizeof(addrStr), "%u", static_cast<unsigned>(event.shortAddress));
        break;

    case InputAddressType::InstanceGroup:
        typeStr = "instance_group";
        snprintf(addrStr, sizeof(addrStr), "%u", static_cast<unsigned>(event.shortAddress));
        break;

    case InputAddressType::Instance:
        typeStr = "instance";
        snprintf(addrStr, sizeof(addrStr), "%u/%u", static_cast<unsigned>(event.instanceType),
                 static_cast<unsigned>(event.instanceNumber));
        break;

    default:
        return;
    }

    char topic[128];
    snprintf(topic, sizeof(topic), "%s/event/%s/%s", m_baseTopic.c_str(), typeStr, addrStr);

    JsonDocument doc;
    doc["type"] = "event";
    doc["bus"] = event.busId;
    doc["address_type"] = typeStr;

    switch (event.addressType) {
    case InputAddressType::Short:
        doc["address"] = event.shortAddress;
        break;
    case InputAddressType::Group:
        doc["group"] = event.shortAddress;
        break;
    case InputAddressType::InstanceGroup:
        doc["instance_group"] = event.shortAddress;
        break;
    case InputAddressType::Instance:
    default:
        break;
    }

    doc["instance"] = event.instanceNumber;
    doc["instance_type"] = event.instanceType;
    doc["event_code"] = event.eventCode;

    const uint16_t eventData = static_cast<uint16_t>(event.eventCode & 0x03FFU);
    if (event.instanceType == 4) {
        doc["illuminance_raw"] = eventData;
    } else if (event.instanceType == 3) {
        if (utils::isValidOccupancyEvent(eventData)) {
            doc["occupied"] = utils::isOccupied(eventData);
            doc["movement"] = utils::hasMovement(eventData);
        }
    }

    char payload[256];
    serializeJson(doc, payload, sizeof(payload));
    m_mqtt.publish(topic, payload, 0, false);
}

void MqttBridge::bridgeTaskRunner(void* arg) {
    static_cast<MqttBridge*>(arg)->bridgeWorkerLoop();
}

void MqttBridge::bridgeWorkerLoop() {
    DaliBridgeEvent daliEv{};
    DaliRawFrame rawFrame{};

    while (m_running.load(std::memory_order_acquire)) {
        if (m_initialSyncPending.exchange(false, std::memory_order_acq_rel)) {
            m_haReplayAtUs = 0;
            if (m_config.get()->hassDiscoveryEnabled) {
                publishHomeAssistantDiscovery();
            }
            replayAllCachedStates();
        }

        if (m_haReplayAtUs > 0 && esp_timer_get_time() >= m_haReplayAtUs) {
            m_haReplayAtUs = 0;
            replayAllCachedStates();
        }

        size_t itemSize = 0;
        if (void* raw = xRingbufferReceive(m_cmdRingBuf, &itemSize, pdMS_TO_TICKS(10))) {
            if (itemSize >= sizeof(MqttIncomingMessage)) {
                MqttIncomingMessage hdr{};
                memcpy(&hdr, raw, sizeof(hdr));
                const size_t expectedSize =
                    sizeof(hdr) + static_cast<size_t>(hdr.topicLen) + 1U + static_cast<size_t>(hdr.payloadLen) + 1U;
                if (hdr.topicLen > 0 && itemSize >= expectedSize) {
                    const auto* base = static_cast<const char*>(raw) + sizeof(hdr);
                    const std::string_view topic(base, hdr.topicLen);
                    const std::string_view payload(base + hdr.topicLen + 1U, hdr.payloadLen);
                    routeIncomingCommand(topic, payload);
                }
            }
            vRingbufferReturnItem(m_cmdRingBuf, raw);
        }

        while (xQueueReceive(m_daliEventsQueue, &daliEv, 0) == pdTRUE) {
            switch (daliEv.kind) {
            case DaliBridgeEvent::Kind::DeviceState:
                publishDeviceStateInternal(daliEv.deviceState);
                break;
            case DaliBridgeEvent::Kind::GroupState:
                publishGroupStateInternal(daliEv.groupState);
                break;
            case DaliBridgeEvent::Kind::InputEvent:
                publishInputEventInternal(daliEv.inputEvent);
                break;
            case DaliBridgeEvent::Kind::DeviceAttributes:
                publishDeviceAttributesInternal(daliEv.attributes);
                break;
            }
        }

        if (m_rawMonitorQueue) {
            while (xQueueReceive(m_rawMonitorQueue, &rawFrame, 0) == pdTRUE) {
                publishRawMonitorFrame(rawFrame);
            }
        }
    }

    m_taskHandle.store(nullptr, std::memory_order_release);
    vTaskDelete(nullptr);
}

void MqttBridge::publishRawMonitorFrame(const DaliRawFrame& frame) const {
    char monTopic[128];
    snprintf(monTopic, sizeof(monTopic), "%s/raw/monitor", m_baseTopic.c_str());

    auto typeStr = "unknown";
    switch (frame.type) {
    case DaliFrameType::Forward16:
        typeStr = "fwd16";
        break;
    case DaliFrameType::Forward24:
        typeStr = "fwd24";
        break;
    case DaliFrameType::Backward8:
        typeStr = "back8";
        break;
    case DaliFrameType::Collision:
        typeStr = "collision";
        break;
    case DaliFrameType::NoiseCorrupted:
        typeStr = "noise";
        break;
    default:
        break;
    }

    char payload[128];
    if (frame.bits == 16) {
        snprintf(payload, sizeof(payload), R"({"type":"%s","bits":16,"data":"%04X","value":%u})", typeStr,
                 static_cast<unsigned>(frame.data & 0xFFFF), static_cast<unsigned>(frame.data & 0xFFFF));
    } else if (frame.bits == 24) {
        snprintf(payload, sizeof(payload), R"({"type":"%s","bits":24,"data":"%06X","value":%u})", typeStr,
                 static_cast<unsigned>(frame.data & 0xFFFFFF), static_cast<unsigned>(frame.data & 0xFFFFFF));
    } else {
        snprintf(payload, sizeof(payload), R"({"type":"%s","bits":%u,"data":"%02X","value":%u})", typeStr,
                 static_cast<unsigned>(frame.bits), static_cast<unsigned>(frame.data & 0xFF),
                 static_cast<unsigned>(frame.data & 0xFF));
    }

    m_mqtt.publish(monTopic, payload, 0, false);
}

void MqttBridge::configRebootTaskRunner(void*) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

void MqttBridge::startAsyncBusOperation(const DaliOperationStatus opStatus, const char* taskName,
                                        const char* startStatus, void (*runner)(void*)) const {
    if (!m_daliRegistry.tryBeginOperation(opStatus)) {
        ESP_LOGW(TAG, "Bus operation is already in progress. Ignoring %s request.", taskName);
        return;
    }
    if (startStatus) {
        publishBusSyncStatus(startStatus);
    }
    if (xTaskCreate(runner, taskName, 6144, const_cast<MqttBridge*>(this), 4, nullptr) != pdPASS) {
        m_daliRegistry.endOperation();
    }
}

void MqttBridge::handleHomeAssistantStatus(std::string_view payload) const {
    if (payload == "online") {
        if (m_haReplayAtUs != 0) {
            ESP_LOGW(TAG, "HA state replay already scheduled, ignoring duplicate birth message.");
            return;
        }

        m_haReplayAtUs = esp_timer_get_time() + 300'000;
        ESP_LOGI(TAG, "Home Assistant is ONLINE (Birth Message received). Scheduling state replay...");

    } else if (payload == "offline") {
        ESP_LOGW(TAG, "Home Assistant is OFFLINE (LWT)");
    }
}

void MqttBridge::routeIncomingCommand(std::string_view topic, std::string_view payload) const {
    const auto cfg = m_config.get();

    if (cfg->hassDiscoveryEnabled) {
        char haStatusTopic[64];
        snprintf(haStatusTopic, sizeof(haStatusTopic), "%s/status", cfg->hassDiscoveryPrefix.c_str());
        if (topic == haStatusTopic) {
            handleHomeAssistantStatus(payload);
            return;
        }
    }

    if (!topic.starts_with(m_baseTopic.c_str())) {
        return;
    }

    std::string_view subTopic = topic;
    subTopic.remove_prefix(m_baseTopic.length());

    if (subTopic == "/raw/tx") {
        handleRawTxCommand(payload);
    } else if (subTopic.starts_with("/light/")) {
        subTopic.remove_prefix(7);
        handleLightCommand(subTopic, payload);
    } else if (subTopic.starts_with("/scene/bus/")) {
        subTopic.remove_prefix(11);
        handleSceneCommand(subTopic, payload);
    } else if (subTopic == "/config/get") {
        handleConfigGetCommand();
    } else if (subTopic == "/config/set") {
        handleConfigSetCommand(payload);
    } else if (subTopic == "/config/group/set") {
        handleGroupConfigCommand(payload);
    } else if (subTopic == "/config/group/get") {
        handleGroupConfigGetCommand();
    } else if (subTopic == "/config/group/refresh") {
        handleGroupRefreshCommand();
    } else if (subTopic == "/config/scene/get") {
        handleSceneConfigGetCommand(payload);
    } else if (subTopic == "/config/scene/set") {
        handleSceneConfigSetCommand(payload);
    } else if (subTopic == "/config/names/get") {
        handleNamesGetCommand();
    } else if (subTopic == "/config/names/set") {
        handleNamesSetCommand(payload);
    } else if (subTopic == "/config/device/remove") {
        handleDeviceRemoveCommand(payload);
    } else if (subTopic == "/config/bus/scan") {
        handleBusScanCommand();
    } else if (subTopic == "/config/bus/initialize") {
        handleBusInitializeCommand();
    } else if (subTopic == "/config/input_device/initialize") {
        handleInputDeviceInitializeCommand();
    } else if (subTopic == "/config/discovery/publish") {
        publishHomeAssistantDiscovery();
    } else if (subTopic == "/cmd/sync") {
        handleSyncCommand(payload);
    } else if (subTopic == "/ota/update") {
        handleOtaCommand(payload);
    } else if (subTopic == "/cmd/query") {
        ESP_LOGI(TAG, "External query command received, replaying state cache...");
        replayAllCachedStates();
    }
}

MqttBridge::ParsedRawFrame MqttBridge::parseRawFrame(const JsonVariantConst v, const uint8_t explicitBits) noexcept {
    ParsedRawFrame pf{};
    if (v.is<const char*>()) {
        std::string_view sv(v.as<const char*>());
        if (sv.starts_with("0x") || sv.starts_with("0X")) {
            sv.remove_prefix(2);
        }
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), pf.data, 16);
        if (ec == std::errc{} && ptr == sv.data() + sv.size() && !sv.empty() && sv.size() <= 6) {
            pf.bits = explicitBits ? explicitBits : ((sv.size() > 4 || pf.data > 0xFFFF) ? 24 : 16);
            pf.valid = true;
        }
    } else if (v.is<uint32_t>()) {
        pf.data = v.as<uint32_t>();
        if (pf.data <= 0xFFFFFF) {
            pf.bits = explicitBits ? explicitBits : ((pf.data > 0xFFFF) ? 24 : 16);
            pf.valid = true;
        }
    }
    if (pf.valid) {
        pf.valid = (pf.bits == 16 && pf.data <= 0xFFFF) || (pf.bits == 24 && pf.data <= 0xFFFFFF);
    }
    return pf;
}

void MqttBridge::handleRawTxCommand(std::string_view payload) const {
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok) {
        return;
    }

    auto syncState = [this](const ParsedRawFrame& pf) {
        if (pf.bits == 16) {
            m_daliRegistry.processSnifferFrame(
                DaliRawFrame{.data = pf.data, .bits = 16, .type = DaliFrameType::Forward16});
        } else if (pf.bits == 24) {
            m_daliRegistry.processInputDeviceFrame(
                DaliRawFrame{.data = pf.data, .bits = 24, .type = DaliFrameType::Forward24});
        }
    };

    const uint8_t bits = doc["bits"].is<uint8_t>() ? doc["bits"].as<uint8_t>() : 0;
    const bool twice = doc["twice"].is<bool>() ? doc["twice"].as<bool>() : false;
    const bool isQuery = doc["query"].is<bool>() ? doc["query"].as<bool>() : false;
    const JsonVariantConst doc_src = !doc["data"].isNull() ? doc["data"] : doc["frame"];

    RawTransactionResult res{.err = ESP_ERR_INVALID_ARG};
    {
        DaliBusLock busLock(m_daliBus);
        if (doc["dt"].is<uint8_t>()) {
            m_daliBus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, doc["dt"].as<uint8_t>(), false);
        }

        if (doc_src.is<JsonArrayConst>()) {
            auto arr = doc_src.as<JsonArrayConst>();
            const size_t count = arr.size();
            for (size_t i = 0; i < count; ++i) {
                const bool isLast = (i + 1 == count);
                const auto pf = parseRawFrame(arr[i], isLast ? bits : 0);
                if (!pf.valid) {
                    res = {.err = ESP_ERR_INVALID_ARG};
                    break;
                }
                res = m_daliBus.sendRawFrame(pf.data, pf.bits, isLast ? isQuery : false, isLast ? twice : false);
                if (res.err != ESP_OK) {
                    break;
                }
                if (!isLast || !isQuery) {
                    syncState(pf);
                }
            }
        } else {
            const auto pf = parseRawFrame(doc_src, bits);
            if (pf.valid) {
                res = m_daliBus.sendRawFrame(pf.data, pf.bits, isQuery, twice);
                if (res.err == ESP_OK && !isQuery) {
                    syncState(pf);
                }
            }
        }
    }

    if (!doc["id"].isNull() || isQuery) {
        JsonDocument resp;
        if (!doc["id"].isNull()) {
            resp["id"] = doc["id"];
        }
        if (res.err == ESP_OK) {
            resp["status"] = "ok";
            if (isQuery && res.response.has_value()) {
                char hexBuf[4];
                snprintf(hexBuf, sizeof(hexBuf), "%02X", *res.response);
                resp["data"] = hexBuf;
                resp["value"] = *res.response;
            }
        } else if (res.err == ESP_ERR_INVALID_CRC) {
            resp["status"] = "collision";
            resp["data"] = "FF";
            resp["value"] = 255;
        } else if (res.err == ESP_ERR_TIMEOUT) {
            resp["status"] = isQuery ? "timeout" : "error";
        } else {
            resp["status"] = "error";
        }

        char resPayload[128];
        serializeJson(resp, resPayload, sizeof(resPayload));

        char resTopic[128];
        snprintf(resTopic, sizeof(resTopic), "%s/raw/rx", m_baseTopic.c_str());
        m_mqtt.publish(resTopic, resPayload, 0, false);
    }
}

void MqttBridge::handleLightCommand(std::string_view targetPath, std::string_view payload) const {
    if (!targetPath.ends_with("/set"))
        return;
    targetPath.remove_suffix(4);

    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok)
        return;

    std::optional<bool> powerState;
    if (doc["state"].is<const char*>()) {
        const auto s = doc["state"].as<const char*>();
        if (strcmp(s, "ON") == 0)
            powerState = true;
        else if (strcmp(s, "OFF") == 0)
            powerState = false;
    }

    std::optional<uint8_t> brightness;
    if (doc["brightness"].is<int>()) {
        brightness = static_cast<uint8_t>(std::clamp(doc["brightness"].as<int>(), 0, 254));
    }

    std::optional<uint16_t> colorTemp;
    if (doc["color_temp"].is<int>()) {
        colorTemp = static_cast<uint16_t>(doc["color_temp"].as<int>());
    }

    struct ParsedColor {
        uint8_t r{}, g{}, b{};
        std::optional<uint8_t> w, a, f;
    };
    std::optional<ParsedColor> color;
    if (doc["color"].is<JsonObject>()) {
        JsonObject c = doc["color"];
        if (c["r"].is<int>() && c["g"].is<int>() && c["b"].is<int>()) {
            ParsedColor pc{
                .r = static_cast<uint8_t>(std::clamp(c["r"].as<int>(), 0, 254)),
                .g = static_cast<uint8_t>(std::clamp(c["g"].as<int>(), 0, 254)),
                .b = static_cast<uint8_t>(std::clamp(c["b"].as<int>(), 0, 254)),
            };
            if (c["w"].is<int>())
                pc.w = static_cast<uint8_t>(std::clamp(c["w"].as<int>(), 0, 254));
            if (c["a"].is<int>())
                pc.a = static_cast<uint8_t>(std::clamp(c["a"].as<int>(), 0, 254));
            if (c["f"].is<int>())
                pc.f = static_cast<uint8_t>(std::clamp(c["f"].as<int>(), 0, 254));
            color = pc;
        }
    }

    auto applyToDevice = [&](const DaliLongAddress_t la) {
        if (powerState.has_value() && !*powerState) {
            m_daliRegistry.setPower(la, false);
            return;
        }
        if (colorTemp.has_value()) {
            m_daliRegistry.setColorTemp(la, *colorTemp);
        }
        if (color.has_value()) {
            m_daliRegistry.setColor(la, color->r, color->g, color->b, color->w, color->a, color->f);
        }
        if (brightness.has_value()) {
            m_daliRegistry.setBrightness(la, *brightness);
        } else if (powerState.has_value()) {
            m_daliRegistry.setPower(la, true);
        }
    };

    if (targetPath == "broadcast") {
        if (powerState.has_value() && !*powerState) {
            m_daliBus.sendGearCommand(DaliAddressType::Broadcast, 0, OpCode::Off);
            m_daliRegistry.requestBroadcastSync(200, 100);
        } else if (brightness.has_value()) {
            m_daliBus.sendDAPC(DaliAddressType::Broadcast, 0, *brightness);
            m_daliRegistry.requestBroadcastSync(200, 100);
        } else if (powerState.has_value()) {
            m_daliBus.sendGearCommand(DaliAddressType::Broadcast, 0, OpCode::RecallMaxLevel);
            m_daliRegistry.requestBroadcastSync(200, 100);
        }
        return;
    }

    if (targetPath.starts_with("bus/")) {
        targetPath.remove_prefix(4);
        const auto grpPos = targetPath.find("/group/");
        if (grpPos != std::string_view::npos) {
            uint8_t busId = 0;
            const auto busPart = targetPath.substr(0, grpPos);
            auto [p1, ec1] = std::from_chars(busPart.data(), busPart.data() + busPart.size(), busId);

            uint8_t groupId = 0;
            const auto grpPart = targetPath.substr(grpPos + 7);
            auto [p2, ec2] = std::from_chars(grpPart.data(), grpPart.data() + grpPart.size(), groupId);

            if (ec1 == std::errc{} && ec2 == std::errc{} && groupId < 16) {
                if (powerState.has_value() && !*powerState) {
                    m_daliRegistry.setGroupPower(busId, groupId, false);
                } else {
                    if (colorTemp.has_value()) {
                        m_daliRegistry.setGroupColorTemp(busId, groupId, *colorTemp);
                    }
                    if (color.has_value()) {
                        m_daliRegistry.setGroupColor(busId, groupId, color->r, color->g, color->b, color->w, color->a,
                                                     color->f);
                    }
                    if (brightness.has_value())
                        m_daliRegistry.setGroupBrightness(busId, groupId, *brightness);
                    else if (powerState.has_value())
                        m_daliRegistry.setGroupPower(busId, groupId, true);
                }
            }
            return;
        }

        const auto shortPos = targetPath.find("/short/");
        if (shortPos != std::string_view::npos) {
            uint8_t busId = 0;
            const auto busPart = targetPath.substr(0, shortPos);
            auto [p1, ec1] = std::from_chars(busPart.data(), busPart.data() + busPart.size(), busId);

            uint8_t sa = 0;
            const auto shortPart = targetPath.substr(shortPos + 7);
            auto [p2, ec2] = std::from_chars(shortPart.data(), shortPart.data() + shortPart.size(), sa);

            if (ec1 == std::errc{} && ec2 == std::errc{} && sa < 64) {
                auto longAddrOpt = m_daliRegistry.getLongAddress(DaliInternalAddr(busId, sa));
                if (longAddrOpt) {
                    applyToDevice(*longAddrOpt);
                }
            }
            return;
        }
    }

    const auto longAddrOpt = utils::stringToLongAddress(targetPath);
    if (!longAddrOpt)
        return;

    applyToDevice(*longAddrOpt);
}

void MqttBridge::handleGroupConfigGetCommand() const {
    std::lock_guard<std::mutex> lock(m_arenaMutex);
    m_bridgeArena.reset();

    constexpr size_t BUF_CAP = 4096;
    auto* outBuf = static_cast<char*>(m_bridgeArena.allocate(BUF_CAP));
    if (!outBuf) {
        ESP_LOGE(TAG, "Failed to allocate %zu bytes for group config response in Arena", BUF_CAP);
        return;
    }

    size_t pos = 0;
    bool truncated = false;
    outBuf[pos++] = '{';

    bool firstDevice = true;
    m_daliRegistry.forEachGroupAssignment([&](const DaliLongAddress_t longAddr, const GroupMask& groups) {
        if (truncated)
            return;

        const auto laStr = utils::longAddressToString(longAddr);
        int n = snprintf(outBuf + pos, BUF_CAP - pos, R"(%s"%s":[)", firstDevice ? "" : ",", laStr.data());
        if (n < 0 || static_cast<size_t>(n) >= BUF_CAP - pos) {
            truncated = true;
            return;
        }
        pos += static_cast<size_t>(n);
        firstDevice = false;

        bool firstGroup = true;
        for (int i = 0; i < 16; ++i) {
            if (groups.test(i)) {
                n = snprintf(outBuf + pos, BUF_CAP - pos, "%s%d", firstGroup ? "" : ",", i);
                if (n < 0 || static_cast<size_t>(n) >= BUF_CAP - pos) {
                    truncated = true;
                    return;
                }
                pos += static_cast<size_t>(n);
                firstGroup = false;
            }
        }

        if (pos + 2 >= BUF_CAP) {
            truncated = true;
            return;
        }
        outBuf[pos++] = ']';
    });

    if (truncated || pos + 1 >= BUF_CAP) {
        ESP_LOGE(TAG, "Group config response exceeded %zu-byte buffer", BUF_CAP);
        return;
    }
    outBuf[pos++] = '}';
    outBuf[pos] = '\0';

    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/group/get/response", m_baseTopic.c_str());
    m_mqtt.publish(resTopic, outBuf, 0, false);
}

void MqttBridge::handleGroupRefreshCommand() const {
    startAsyncBusOperation(DaliOperationStatus::RefreshingGroups, "mqtt_grp_ref", nullptr, [](void* arg) {
        auto* self = static_cast<MqttBridge*>(arg);
        self->m_daliRegistry.refreshGroupAssignmentsFromBus();
        self->publishAllDeviceGroups();
        self->handleGroupConfigGetCommand();
        self->m_daliRegistry.endOperation();
        vTaskDelete(nullptr);
    });
}

void MqttBridge::handleGroupConfigCommand(std::string_view payload) const {
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok)
        return;

    if (!doc["long_address"].is<const char*>() || !doc["group"].is<int>() || !doc["state"].is<const char*>())
        return;

    const auto longAddrOpt = utils::stringToLongAddress(doc["long_address"].as<const char*>());
    if (!longAddrOpt)
        return;

    const uint8_t group = doc["group"].as<uint8_t>();
    const bool assigned = (strcmp(doc["state"].as<const char*>(), "add") == 0);

    if (m_daliRegistry.setDeviceGroupMembership(*longAddrOpt, group, assigned) == ESP_OK) {
        const auto assignments = m_daliRegistry.getGroupAssignments();
        const auto it = assignments.find(*longAddrOpt);
        publishDeviceGroups(*longAddrOpt, (it != assignments.end()) ? it->second : GroupMask{});
    }
}

void MqttBridge::handleSceneCommand(std::string_view busStr, std::string_view payload) const {
    uint8_t busId = 0;
    if (!busStr.empty()) {
        std::from_chars(busStr.data(), busStr.data() + busStr.size(), busId);
    }

    if (payload.starts_with("Scene ")) {
        const auto scenePart = payload.substr(6);
        uint8_t sceneId = 0;
        auto [ptr, ec] = std::from_chars(scenePart.data(), scenePart.data() + scenePart.size(), sceneId);

        if (ec == std::errc{} && sceneId < 16) {
            m_daliRegistry.activateScene(busId, sceneId);
        }
        return;
    }

    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok)
        return;

    if (doc["scene"].is<int>()) {
        m_daliRegistry.activateScene(busId, doc["scene"].as<uint8_t>());
    }
}

void MqttBridge::handleSyncCommand(std::string_view payload) const {
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok)
        return;

    if (doc["addr_type"].is<const char*>() && strcmp(doc["addr_type"].as<const char*>(), "broadcast") == 0) {
        uint32_t delayMs = doc["delay_ms"].is<uint32_t>() ? doc["delay_ms"].as<uint32_t>() : 200;
        uint32_t staggerMs = doc["stagger_ms"].is<uint32_t>() ? doc["stagger_ms"].as<uint32_t>() : 1400;
        m_daliRegistry.requestBroadcastSync(delayMs, staggerMs);
        return;
    }

    if (doc["address"].is<const char*>()) {
        const auto longAddrOpt = utils::stringToLongAddress(doc["address"].as<const char*>());
        if (longAddrOpt) {
            auto intAddr = m_daliRegistry.getInternalAddress(*longAddrOpt);
            if (intAddr) {
                m_daliRegistry.requestSync(*intAddr, doc["delay_ms"].as<uint32_t>());
            }
        }
    }
}

void MqttBridge::publishOtaStatus(const OtaStatus status, const uint8_t pct, const char* message,
                                  const bool retain) const {
    if (!m_mqtt.isConnected()) {
        return;
    }
    char topic[128];
    snprintf(topic, sizeof(topic), "%s/ota/status", m_baseTopic.c_str());

    const auto snap = m_ota.getSnapshot();
    JsonDocument doc;
    doc["status"] = (status == OtaStatus::InProgress) ? "in_progress"
                    : (status == OtaStatus::Success)  ? "success"
                    : (status == OtaStatus::Failed)   ? "failed"
                                                      : "idle";
    doc["version"] = DALIMQTT_VERSION;
    doc["partition"] = snap.runningPartition.c_str();
    doc["pending_verify"] = snap.pendingVerify;
    doc["percentage"] = pct;
    if (message && message[0] != '\0') {
        doc["message"] = message;
    }

    char payload[256];
    serializeJson(doc, payload, sizeof(payload));
    m_mqtt.publish(topic, payload, 0, retain);
}

void MqttBridge::publishTelemetry() const {
    if (!m_mqtt.isConnected())
        return;

    char topic[128];

    snprintf(topic, sizeof(topic), "%s/ip_addr", m_baseTopic.c_str());
    m_mqtt.publish(topic, m_network.getIpAddress().c_str(), 0, true);

    const auto busStats = m_daliBus.getStats();
    const int64_t nowUs = esp_timer_get_time();
    const unsigned long long uptimeSec = (nowUs > 0) ? static_cast<unsigned long long>(nowUs / 1'000'000) : 0ULL;

    char payload[256];
    snprintf(
        payload, sizeof(payload),
        R"({"uptime_seconds":%llu,"free_heap":%lu,"bus_stats":{"tx_frames":%lu,"rx_frames":%lu,"collisions":%lu,"noise_corrupted":%lu,"timeouts":%lu,"tx_retries":%lu}})",
        uptimeSec, static_cast<unsigned long>(esp_get_free_heap_size()), static_cast<unsigned long>(busStats.txFrames),
        static_cast<unsigned long>(busStats.rxFrames), static_cast<unsigned long>(busStats.collisions),
        static_cast<unsigned long>(busStats.noiseCorrupted), static_cast<unsigned long>(busStats.timeouts),
        static_cast<unsigned long>(busStats.txRetries));

    snprintf(topic, sizeof(topic), "%s/system/stats", m_baseTopic.c_str());
    m_mqtt.publish(topic, payload, 0, false);
}

void MqttBridge::handleConfigGetCommand() const {
    std::lock_guard<std::mutex> lock(m_arenaMutex);
    m_bridgeArena.reset();

    memory::JsonArenaAllocator allocator(m_bridgeArena);
    JsonDocument doc(&allocator);

    const auto cfg = m_config.get();
    ConfigJson::serialize(*cfg, doc, /*maskSecrets=*/true);

    const size_t jsonSize = measureJson(doc) + 1;
    auto outBuf = static_cast<char*>(m_bridgeArena.allocate(jsonSize));
    if (!outBuf) {
        ESP_LOGE(TAG, "Failed to allocate buffer for config response in Arena");
        return;
    }

    serializeJson(doc, outBuf, jsonSize);

    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/get/response", m_baseTopic.c_str());
    m_mqtt.publish(resTopic, outBuf, 0, false);
}

void MqttBridge::handleConfigSetCommand(std::string_view payload) const {
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok) {
        return;
    }

    auto newCfg = *m_config.get();
    const auto result = ConfigJson::apply(doc, newCfg);

    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/set/response", m_baseTopic.c_str());

    if (!result.success) {
        char errBuf[128];
        snprintf(errBuf, sizeof(errBuf), R"({"status":"error","message":"%s"})", result.errorMessage);
        m_mqtt.publish(resTopic, errBuf, 0, false);
        return;
    }

    const esp_err_t err = m_config.save(newCfg);

    char resPayload[128];
    snprintf(resPayload, sizeof(resPayload), R"({"status":"%s","reboot":%s})", (err == ESP_OK) ? "ok" : "error",
             result.requiresReboot ? "true" : "false");
    m_mqtt.publish(resTopic, resPayload, 0, false);

    if (err != ESP_OK)
        return;

    m_daliRegistry.setPollIntervalMs(newCfg.daliPollIntervalMs);
    if (result.hassDiscoveryToggled && !result.requiresReboot) {
        publishHomeAssistantDiscovery();
    }

    if (result.requiresReboot) {
        ESP_LOGW(TAG, "Critical configuration changed via MQTT. Rebooting in 1s...");
        xTaskCreate(configRebootTaskRunner, "mqtt_reboot_task", 2048, nullptr, 5, nullptr);
    }
}

void MqttBridge::handleSceneConfigGetCommand(std::string_view payload) const {
    uint8_t sceneId = 0;
    uint8_t busId = 0;
    {
        JsonDocument reqDoc;
        if (deserializeJson(reqDoc, payload.data(), payload.size()) != DeserializationError::Ok)
            return;

        if (!reqDoc["scene"].is<int>())
            return;

        sceneId = reqDoc["scene"].as<uint8_t>();
        busId = reqDoc["bus"].is<int>() ? reqDoc["bus"].as<uint8_t>() : 0;
    }

    const auto levels = m_daliRegistry.querySceneLevels(busId, sceneId);

    std::lock_guard<std::mutex> lock(m_arenaMutex);
    m_bridgeArena.reset();

    memory::JsonArenaAllocator allocator(m_bridgeArena);
    JsonDocument respDoc(&allocator);
    respDoc["bus"] = busId;
    respDoc["scene"] = sceneId;
    const auto lObj = respDoc["levels"].to<JsonObject>();

    for (uint8_t sa = 0; sa < 64; ++sa) {
        if (levels[sa] != 255) {
            auto laOpt = m_daliRegistry.getLongAddress(DaliInternalAddr(busId, sa));
            if (laOpt) {
                lObj[utils::longAddressToString(*laOpt).data()] = levels[sa];
            }
        }
    }

    if (respDoc.overflowed()) {
        ESP_LOGE(TAG, "Arena overflow while serializing scene levels");
        return;
    }

    const size_t jsonSize = measureJson(respDoc) + 1;
    auto* outBuf = static_cast<char*>(m_bridgeArena.allocate(jsonSize));
    if (!outBuf) {
        ESP_LOGE(TAG, "Failed to allocate %zu bytes for scene config response in Arena", jsonSize);
        return;
    }

    serializeJson(respDoc, outBuf, jsonSize);

    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/scene/get/response", m_baseTopic.c_str());
    m_mqtt.publish(resTopic, outBuf, 0, false);
}

void MqttBridge::handleSceneConfigSetCommand(std::string_view payload) const {
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok)
        return;

    if (!doc["scene"].is<int>())
        return;

    const uint8_t sceneId = doc["scene"].as<uint8_t>();
    const uint8_t busId = doc["bus"].is<int>() ? doc["bus"].as<uint8_t>() : 0;

    SceneLevels levels = m_daliRegistry.querySceneLevels(busId, sceneId);

    if (doc["levels"].is<JsonObject>()) {
        for (JsonPair kv : doc["levels"].as<JsonObject>()) {
            auto laOpt = utils::stringToLongAddress(kv.key().c_str());
            if (laOpt) {
                auto intAddr = m_daliRegistry.getInternalAddress(*laOpt);
                if (intAddr) {
                    levels[intAddr->shortAddr()] = kv.value().as<uint8_t>();
                }
            }
        }
    } else if (doc["address"].is<const char*>() && doc["level"].is<int>()) {
        auto laOpt = utils::stringToLongAddress(doc["address"].as<const char*>());
        if (laOpt) {
            auto intAddr = m_daliRegistry.getInternalAddress(*laOpt);
            if (intAddr) {
                levels[intAddr->shortAddr()] = doc["level"].as<uint8_t>();
            }
        }
    }

    const esp_err_t err = m_daliRegistry.saveSceneLevels(busId, sceneId, levels);

    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/scene/set/response", m_baseTopic.c_str());
    char resPayload[64];
    snprintf(resPayload, sizeof(resPayload), R"({"status":"%s","scene":%d})", (err == ESP_OK) ? "ok" : "error",
             sceneId);
    m_mqtt.publish(resTopic, resPayload, 0, false);
}

void MqttBridge::handleNamesGetCommand() const {
    std::lock_guard<std::mutex> lock(m_arenaMutex);
    m_bridgeArena.reset();

    auto buf = static_cast<char*>(m_bridgeArena.allocate(utils::MAX_NAMES_JSON_SIZE));
    if (!buf)
        return;

    strncpy(buf, "{}", utils::MAX_NAMES_JSON_SIZE);

    const NvsHandle nvs(NVS_NAMES_NAMESPACE, NVS_READONLY);
    if (nvs) {
        size_t len = utils::MAX_NAMES_JSON_SIZE;
        nvs_get_str(nvs.get(), "names_json", buf, &len);
    }

    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/names/get/response", m_baseTopic.c_str());
    m_mqtt.publish(resTopic, buf, 0, false);
}

void MqttBridge::handleNamesSetCommand(std::string_view payload) const {
    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/names/set/response", m_baseTopic.c_str());
    auto publishResult = [&](const bool ok) {
        char resPayload[64];
        snprintf(resPayload, sizeof(resPayload), R"({"status":"%s"})", ok ? "ok" : "error");
        m_mqtt.publish(resTopic, resPayload, 0, false);
    };

    esp_err_t err = ESP_FAIL;
    {
        std::lock_guard<std::mutex> lock(m_arenaMutex);
        m_bridgeArena.reset();

        auto* ioBuf = static_cast<char*>(m_bridgeArena.allocate(utils::MAX_NAMES_JSON_SIZE));
        if (!ioBuf) {
            publishResult(false);
            return;
        }

        {
            JsonDocument incoming;
            if (deserializeJson(incoming, payload.data(), payload.size()) != DeserializationError::Ok ||
                !incoming.is<JsonObject>()) {
                publishResult(false);
                return;
            }

            JsonDocument currentNames;
            {
                const NvsHandle readNvs(NVS_NAMES_NAMESPACE, NVS_READONLY);
                if (readNvs) {
                    size_t existingLen = 0;
                    const esp_err_t sizeErr = nvs_get_str(readNvs.get(), "names_json", nullptr, &existingLen);
                    if (sizeErr == ESP_OK && existingLen > 1) {
                        if (existingLen > utils::MAX_NAMES_JSON_SIZE) {
                            ESP_LOGE(TAG, "Stored names_json exceeds max size (%zu bytes)", existingLen);
                            publishResult(false);
                            return;
                        }
                        if (nvs_get_str(readNvs.get(), "names_json", ioBuf, &existingLen) != ESP_OK) {
                            ESP_LOGE(TAG, "Failed to read existing names_json from NVS");
                            publishResult(false);
                            return;
                        }
                        if (deserializeJson(currentNames, static_cast<const char*>(ioBuf)) !=
                                DeserializationError::Ok ||
                            !currentNames.is<JsonObject>()) {
                            ESP_LOGE(TAG, "Failed to parse existing names_json");
                            publishResult(false);
                            return;
                        }
                    } else if (sizeErr != ESP_ERR_NVS_NOT_FOUND && sizeErr != ESP_OK) {
                        ESP_LOGE(TAG, "Failed to query names_json size: %s", esp_err_to_name(sizeErr));
                        publishResult(false);
                        return;
                    }
                }
            }

            if (currentNames.isNull()) {
                currentNames.to<JsonObject>();
            }

            for (JsonPair kv : incoming.as<JsonObject>()) {
                if (kv.value().isNull() || (kv.value().is<const char*>() && kv.value().as<const char*>()[0] == '\0')) {
                    currentNames.remove(kv.key().c_str());
                } else {
                    currentNames[kv.key()] = kv.value();
                }
            }

            if (currentNames.overflowed()) {
                ESP_LOGE(TAG, "Out of memory while merging device names");
                publishResult(false);
                return;
            }

            const size_t outSize = measureJson(currentNames) + 1;
            if (outSize > utils::MAX_NAMES_JSON_SIZE) {
                ESP_LOGE(TAG, "Merged names_json exceeds max size (%zu > %zu)", outSize, utils::MAX_NAMES_JSON_SIZE);
                publishResult(false);
                return;
            }

            serializeJson(currentNames, ioBuf, utils::MAX_NAMES_JSON_SIZE);
        }

        const NvsHandle writeNvs(NVS_NAMES_NAMESPACE, NVS_READWRITE);
        if (writeNvs) {
            err = nvs_set_str(writeNvs.get(), "names_json", ioBuf);
            if (err == ESP_OK) {
                err = nvs_commit(writeNvs.get());
            }
        }
    }

    if (err == ESP_OK && m_config.get()->hassDiscoveryEnabled) {
        publishHomeAssistantDiscovery();
    }

    publishResult(err == ESP_OK);
}

void MqttBridge::clearRetainedDeviceTopics(MqttClient& mqtt, const ConfigStructure& cfg,
                                           const DaliLongAddress_t longAddr, const uint8_t busId) {
    if (!mqtt.isConnected())
        return;

    const auto addrStr = utils::longAddressToString(longAddr);
    char topic[128];

    snprintf(topic, sizeof(topic), "%s/light/%s/attributes", cfg.mqttBaseTopic.c_str(), addrStr.data());
    mqtt.publish(topic, "", 1, true);

    snprintf(topic, sizeof(topic), "%s/light/%s/groups", cfg.mqttBaseTopic.c_str(), addrStr.data());
    mqtt.publish(topic, "", 1, true);

    if (cfg.hassDiscoveryEnabled) {
        snprintf(topic, sizeof(topic), "%s/light/dali_%s_b%u_la_%s/config", cfg.hassDiscoveryPrefix.c_str(),
                 cfg.clientId.c_str(), static_cast<unsigned>(busId), addrStr.data());
        mqtt.publish(topic, "", 1, true);

        snprintf(topic, sizeof(topic), "%s/binary_sensor/dali_%s_b%u_la_%s_fault/config",
                 cfg.hassDiscoveryPrefix.c_str(), cfg.clientId.c_str(), static_cast<unsigned>(busId), addrStr.data());
        mqtt.publish(topic, "", 1, true);
    }
}

void MqttBridge::handleDeviceRemoveCommand(const std::string_view payload) const {
    char resTopic[128];
    snprintf(resTopic, sizeof(resTopic), "%s/config/device/remove/response", m_baseTopic.c_str());

    auto publishError = [&](const char* msg) {
        char errPayload[128];
        snprintf(errPayload, sizeof(errPayload), R"({"status":"error","message":"%s"})", msg);
        m_mqtt.publish(resTopic, errPayload, 0, false);
    };

    if (m_ota.isUpdating()) {
        publishError("OTA update in progress");
        return;
    }

    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) != DeserializationError::Ok) {
        publishError("Invalid JSON");
        return;
    }

    const char* rawAddr = doc["long_address"].is<const char*>() ? doc["long_address"].as<const char*>()
                          : doc["address"].is<const char*>()    ? doc["address"].as<const char*>()
                                                                : nullptr;
    if (!rawAddr) {
        publishError("Missing address");
        return;
    }

    const auto laOpt = utils::stringToLongAddress(rawAddr);
    if (!laOpt) {
        publishError("Invalid address");
        return;
    }

    DaliInternalAddr removedAddr{};
    bool isInput = false;
    const esp_err_t err = m_daliRegistry.removeDevice(*laOpt, &removedAddr, &isInput);
    if (err == ESP_ERR_INVALID_STATE) {
        publishError("Bus operation in progress");
        return;
    }
    if (err == ESP_ERR_NOT_FOUND) {
        publishError("Device not found");
        return;
    }
    if (err != ESP_OK) {
        publishError("Failed to remove device");
        return;
    }

    if (!isInput) {
        clearRetainedDeviceTopics(m_mqtt, *m_config.get(), *laOpt, removedAddr.bus());
    }

    const auto addrStr = utils::longAddressToString(*laOpt);
    char okPayload[64];
    snprintf(okPayload, sizeof(okPayload), R"({"status":"ok","address":"%s"})", addrStr.data());
    m_mqtt.publish(resTopic, okPayload, 0, false);
}

void MqttBridge::publishBusSyncStatus(const char* status, const char* lastAction) const {
    char topic[128];
    snprintf(topic, sizeof(topic), "%s/config/bus/sync_status", m_baseTopic.c_str());

    char payload[128];
    if (lastAction) {
        snprintf(payload, sizeof(payload), R"({"status":"%s","last_action":"%s"})", status, lastAction);
    } else {
        snprintf(payload, sizeof(payload), R"({"status":"%s"})", status);
    }

    m_mqtt.publish(topic, payload, 0, false);
}

void MqttBridge::handleBusScanCommand() const {
    startAsyncBusOperation(DaliOperationStatus::Scanning, "mqtt_scan_task", "scanning", [](void* arg) {
        auto* self = static_cast<MqttBridge*>(arg);
        self->m_daliRegistry.scanBus();
        self->m_daliRegistry.refreshGroupAssignmentsFromBus();
        self->publishBusSyncStatus("idle", "scan_complete");
        self->m_daliRegistry.endOperation();
        vTaskDelete(nullptr);
    });
}

void MqttBridge::handleBusInitializeCommand() const {
    startAsyncBusOperation(DaliOperationStatus::Initializing, "mqtt_init_task", "initializing", [](void* arg) {
        auto* self = static_cast<MqttBridge*>(arg);
        self->m_daliRegistry.commissionNewDevices();
        self->m_daliRegistry.refreshGroupAssignmentsFromBus();
        self->publishBusSyncStatus("idle", "init_complete");
        self->m_daliRegistry.endOperation();
        vTaskDelete(nullptr);
    });
}

void MqttBridge::handleInputDeviceInitializeCommand() const {
    startAsyncBusOperation(DaliOperationStatus::Initializing, "mqtt_inp_init_task", "initializing", [](void* arg) {
        auto* self = static_cast<MqttBridge*>(arg);
        self->m_daliRegistry.commission24BitDevices();
        self->m_daliRegistry.refreshGroupAssignmentsFromBus();
        self->publishBusSyncStatus("idle", "input_init_complete");
        self->m_daliRegistry.endOperation();
        vTaskDelete(nullptr);
    });
}

MqttBridge::DeviceAttributesEvent MqttBridge::makeDeviceAttributesEvent(const ControlGear& gear) noexcept {
    DeviceAttributesEvent ev{};
    ev.longAddress = gear.longAddress;
    ev.internalAddress = gear.internalAddress;
    ev.minLevel = gear.minLevel;
    ev.maxLevel = gear.maxLevel;
    ev.powerOnLevel = gear.powerOnLevel;
    ev.systemFailureLevel = gear.systemFailureLevel;
    ev.deviceType = gear.deviceType;
    strncpy(ev.gtin, gear.gtin.c_str(), sizeof(ev.gtin) - 1);
    ev.gtin[sizeof(ev.gtin) - 1] = '\0';
    return ev;
}

void MqttBridge::onDaliDeviceAttributesLoaded(const ControlGear& gear, void* ctx) {
    const auto* self = static_cast<MqttBridge*>(ctx);
    if (self->m_daliEventsQueue) {
        const DaliBridgeEvent qEv(makeDeviceAttributesEvent(gear));
        xQueueSend(self->m_daliEventsQueue, &qEv, 0);
    }
}

void MqttBridge::publishDeviceAttributesInternal(const DeviceAttributesEvent& attrs) const {
    if (!m_mqtt.isConnected())
        return;

    const auto addrStr = utils::longAddressToString(attrs.longAddress);

    char topic[128];
    snprintf(topic, sizeof(topic), "%s/light/%s/attributes", m_baseTopic.c_str(), addrStr.data());

    JsonDocument doc;
    doc["short_address"] = attrs.internalAddress.shortAddr();
    doc["bus"] = attrs.internalAddress.bus();
    if (attrs.deviceType.has_value()) {
        doc["device_type"] = *attrs.deviceType;
    }
    if (attrs.gtin[0] != '\0') {
        doc["gtin"] = attrs.gtin;
    }
    doc["dev_min_level"] = attrs.minLevel;
    doc["dev_max_level"] = attrs.maxLevel;
    doc["dev_power_on_level"] = attrs.powerOnLevel;
    doc["dev_system_failure_level"] = attrs.systemFailureLevel;

    char payload[384];
    serializeJson(doc, payload, sizeof(payload));
    m_mqtt.publish(topic, payload, 1, true);
}

void MqttBridge::publishDeviceGroups(const DaliLongAddress_t longAddr, const GroupMask& groups) const {
    const auto addrStr = utils::longAddressToString(longAddr);

    char topic[128];
    snprintf(topic, sizeof(topic), "%s/light/%s/groups", m_baseTopic.c_str(), addrStr.data());

    JsonDocument doc;
    auto grpArr = doc["groups"].to<JsonArray>();
    for (size_t i = 0; i < 16; ++i) {
        if (groups.test(i)) {
            grpArr.add(i);
        }
    }

    char payload[128];
    serializeJson(doc, payload, sizeof(payload));
    m_mqtt.publish(topic, payload, 1, true);
}

void MqttBridge::publishAllDeviceGroups() const {
    struct GroupEntry {
        DaliLongAddress_t longAddr;
        uint16_t maskBits;
    };

    GroupEntry entries[GroupAssignments::MAX_SIZE]{};
    size_t count = 0;
    m_daliRegistry.forEachGroupAssignment([&](const DaliLongAddress_t longAddr, const GroupMask& mask) {
        if (count < GroupAssignments::MAX_SIZE) {
            entries[count++] = GroupEntry{.longAddr = longAddr, .maskBits = static_cast<uint16_t>(mask.to_ulong())};
        }
    });

    for (size_t i = 0; i < count; ++i) {
        publishDeviceGroups(entries[i].longAddr, GroupMask(entries[i].maskBits));
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

void MqttBridge::handleOtaCommand(std::string_view payload) const {
    if (m_ota.isUpdating()) {
        ESP_LOGW(TAG, "Ignoring MQTT OTA command: update already in progress");
        return;
    }

    while (!payload.empty() &&
           (payload.front() == ' ' || payload.front() == '\t' || payload.front() == '\r' || payload.front() == '\n')) {
        payload.remove_prefix(1);
    }
    while (!payload.empty() &&
           (payload.back() == ' ' || payload.back() == '\t' || payload.back() == '\r' || payload.back() == '\n')) {
        payload.remove_suffix(1);
    }

    if (payload.empty()) {
        publishOtaStatus(OtaStatus::Failed, 0, "Empty OTA payload");
        return;
    }

    std::string_view url;
    std::string_view sha256;
    JsonDocument doc;

    if (payload.starts_with("http://") || payload.starts_with("https://")) {
        url = payload;
    } else if (deserializeJson(doc, payload.data(), payload.size()) == DeserializationError::Ok &&
               doc["url"].is<const char*>()) {
        url = doc["url"].as<const char*>();
        if (!doc["sha256"].isNull()) {
            if (!doc["sha256"].is<const char*>()) {
                publishOtaStatus(OtaStatus::Failed, 0, "Invalid sha256 field (expected hex string)");
                return;
            }
            sha256 = doc["sha256"].as<const char*>();
        }
    } else {
        publishOtaStatus(OtaStatus::Failed, 0, "Expected HTTP(S) URL or JSON {\"url\":...}");
        return;
    }

    ESP_LOGI(TAG, "MQTT OTA update requested: %.*s", static_cast<int>(url.size()), url.data());
    const esp_err_t err = m_ota.startFromUrl(url, sha256);
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Ignoring MQTT OTA command: update already in progress");
    } else if (err == ESP_ERR_INVALID_ARG) {
        publishOtaStatus(OtaStatus::Failed, 0, "Invalid OTA URL or SHA-256");
    } else if (err != ESP_OK) {
        publishOtaStatus(OtaStatus::Failed, 0, "Failed to start OTA update");
    }
}
} // namespace daliMQTT