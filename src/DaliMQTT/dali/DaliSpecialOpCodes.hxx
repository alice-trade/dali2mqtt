//  Copyright (c) 2026 Alice-Trade Inc.
//  SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_DALISPECIALOPCODES_HXX
#define DALIMQTT_DALISPECIALOPCODES_HXX

#include <cstdint>

namespace daliMQTT {

// IEC 62386-102
enum class SpecialOpCode : uint8_t {
    Terminate = 0xA1,
    Dtr0 = 0xA3,
    Initialise = 0xA5,
    Randomise = 0xA7,
    Compare = 0xA9,
    Withdraw = 0xAB,
    Ping = 0xAD,
    SearchAddrH = 0xB1,
    SearchAddrM = 0xB3,
    SearchAddrL = 0xB5,
    ProgramShortAddr = 0xB7,
    VerifyShortAddr = 0xB9,
    QueryShortAddr = 0xBB,
    PhysicalSelection = 0xBD,
    EnableDeviceTypeX = 0xC1,
    Dtr1 = 0xC3,
    Dtr2 = 0xC5,
    WriteMemoryLocation = 0xC7,
    WriteMemoryLocNoReply = 0xC9
};

// IEC 62386-103 Table 22 (Control Device Special Commands)
namespace DeviceSpecialOpCode {
    inline constexpr uint8_t Terminate = 0x00;
    inline constexpr uint8_t Initialise = 0x01;
    inline constexpr uint8_t Randomise = 0x02;
    inline constexpr uint8_t Compare = 0x03;
    inline constexpr uint8_t Withdraw = 0x04;
    inline constexpr uint8_t SearchAddrH = 0x05;
    inline constexpr uint8_t SearchAddrM = 0x06;
    inline constexpr uint8_t SearchAddrL = 0x07;
    inline constexpr uint8_t ProgramShortAddr = 0x08;
    inline constexpr uint8_t VerifyShortAddr = 0x09;
} // namespace DeviceSpecialOpCode

} // namespace daliMQTT

#endif // DALIMQTT_DALISPECIALOPCODES_HXX
