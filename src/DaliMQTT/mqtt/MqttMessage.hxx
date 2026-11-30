// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_MQTTMESSAGE_HXX
#define DALIMQTT_MQTTMESSAGE_HXX

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace daliMQTT {

struct MqttIncomingMessage {
    static constexpr size_t MAX_TOPIC_LEN = 96;
    static constexpr size_t MAX_PAYLOAD_LEN = 1280;

    char topic[MAX_TOPIC_LEN + 1]{};
    uint16_t topicLen{0};
    char payload[MAX_PAYLOAD_LEN + 1]{};
    uint16_t payloadLen{0};
};
static_assert(std::is_trivially_copyable_v<MqttIncomingMessage>,
              "MqttIncomingMessage must be trivially copyable for FreeRTOS queue");

} // namespace daliMQTT

#endif // DALIMQTT_MQTTMESSAGE_HXX