// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_DALISENSORMATH_HXX
#define DALIMQTT_DALISENSORMATH_HXX

#include <cmath>
#include <cstdint>

namespace daliMQTT::utils {

/**
 * @brief Convert an 8-bit logarithmic light sensor value into approximate lux.
 *        0x00 ("unavailable") and 0xFF ("MASK") return 0.0f.
 */
inline float rawToLux(const uint8_t raw) noexcept {
    return (raw > 0 && raw < 0xFFU) ? powf(10.0f, (static_cast<float>(raw) - 1.0f) / 40.0f) : 0.0f;
}


constexpr bool isValidOccupancyEvent(const uint16_t eventCode) noexcept {
    return (eventCode & 0xFFF0U) == 0;
}

/**
 * @brief IEC 62386-303 bit 0: 1 = movement detected, 0 = no movement.
 */
constexpr bool hasMovement(const uint16_t eventCode) noexcept {
    return isValidOccupancyEvent(eventCode) && ((eventCode & 0x01U) != 0);
}

/**
 * @brief IEC 62386-303 bit 1: 1 = occupied, 0 = vacant.
 */
constexpr bool isOccupied(const uint16_t eventCode) noexcept {
    return isValidOccupancyEvent(eventCode) && ((eventCode & 0x02U) != 0);
}

} // namespace daliMQTT::utils

#endif // DALIMQTT_DALISENSORMATH_HXX