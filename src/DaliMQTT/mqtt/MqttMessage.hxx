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
    static constexpr size_t MAX_PAYLOAD_LEN = 4096;

    uint16_t topicLen{0};
    uint16_t payloadLen{0};
};
static_assert(sizeof(MqttIncomingMessage) == 4, "MqttIncomingMessage header must stay compact");
static_assert(std::is_trivially_copyable_v<MqttIncomingMessage>,
              "MqttIncomingMessage must be trivially copyable for ringbuffer");

} // namespace daliMQTT

#endif // DALIMQTT_MQTTMESSAGE_HXX