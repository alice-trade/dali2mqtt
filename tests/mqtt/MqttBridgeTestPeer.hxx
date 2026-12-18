// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_TEST_MQTTBRIDGETESTPEER_HXX
#define DALIMQTT_TEST_MQTTBRIDGETESTPEER_HXX

#include "mqtt/MqttBridge.hxx"
#include <ArduinoJson.h>
#include <string_view>

namespace daliMQTT {

struct MqttBridgeTestPeer {
    static void setBaseTopic(MqttBridge& bridge, const char* baseTopic) { bridge.m_baseTopic = baseTopic; }
    static void publishDeviceAttributes(const MqttBridge& bridge, const ControlGear& gear) {
        bridge.publishDeviceAttributesInternal(MqttBridge::makeDeviceAttributesEvent(gear));
    }
    static void publishDeviceGroups(const MqttBridge& bridge, const DaliLongAddress_t la, const GroupMask& mask) {
        bridge.publishDeviceGroups(la, mask);
    }
    static MqttBridge::ParsedRawFrame parseRawFrame(const JsonVariantConst v, const uint8_t explicitBits) noexcept {
        return MqttBridge::parseRawFrame(v, explicitBits);
    }
    static void route(const MqttBridge& bridge, const std::string_view topic, const std::string_view payload) {
        bridge.routeIncomingCommand(topic, payload);
    }
    static void handleRawTx(const MqttBridge& bridge, const std::string_view payload) {
        bridge.handleRawTxCommand(payload);
    }
    static void handleNamesSet(const MqttBridge& bridge, const std::string_view payload) {
        bridge.handleNamesSetCommand(payload);
    }
};

} // namespace daliMQTT

#endif // DALIMQTT_TEST_MQTTBRIDGETESTPEER_HXX