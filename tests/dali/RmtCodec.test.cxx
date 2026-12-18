// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dali/RmtDaliTransceiver.hxx"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <unity.h>

namespace daliMQTT {

struct RmtCodecTestPeer {
    static size_t encode(RmtDaliTransceiver& phy, const uint32_t data, const uint8_t bits) noexcept {
        return phy.encodeManchester(data, bits);
    }
    static const rmt_symbol_word_t* txBuf(const RmtDaliTransceiver& phy) noexcept { return phy.m_txBuffer; }
    static void decode(RmtDaliTransceiver& phy, const rmt_symbol_word_t* syms, const size_t count) noexcept {
        phy.decodeSymbols(syms, count);
    }
    static void setTxEchoExpectation(RmtDaliTransceiver& phy, const uint32_t data, const uint8_t bits) noexcept {
        phy.m_txState = {.active = true, .data = data, .bits = bits, .startTs = 0};
    }
    static bool isTxEchoActive(const RmtDaliTransceiver& phy) noexcept { return phy.m_txState.active; }
    static constexpr uint32_t teUs() noexcept { return RmtDaliTransceiver::Timing::T_TE_US; }
    static constexpr uint32_t glitchLimitUs() noexcept { return RmtDaliTransceiver::Timing::GLITCH_FILTER_US; }
    static constexpr uint32_t idleThreshUs() noexcept { return RmtDaliTransceiver::Timing::RX_IDLE_THRESH_NS / 1000U; }
    static constexpr uint8_t lvlIdle() noexcept { return RmtDaliTransceiver::Timing::LEVEL_IDLE; }
    static constexpr uint8_t lvlActive() noexcept { return RmtDaliTransceiver::Timing::LEVEL_ACTIVE; }
    static constexpr rmt_symbol_word_t sym(const uint32_t d0, const uint8_t l0, const uint32_t d1,
                                           const uint8_t l1) noexcept {
        return RmtDaliTransceiver::makeSymbol(d0, l0, d1, l1);
    }
};

} // namespace daliMQTT

using namespace daliMQTT;

namespace {

struct PhyCapture {
    uint32_t count{0};
    DaliRawFrame frame{};
};

void capturePhyFrame(const DaliRawFrame& frame, void* ctx) {
    auto* cap = static_cast<PhyCapture*>(ctx);
    cap->count++;
    cap->frame = frame;
}

size_t txToRxWireSymbols(const rmt_symbol_word_t* tx, const size_t txCount, rmt_symbol_word_t* rxOut,
                         const size_t rxCap, const int32_t activeDeltaUs = 0, const bool explicitIdleStop = false) {
    struct Pulse {
        uint32_t dur{0};
        uint8_t lvl{0};
    };
    std::array<Pulse, 96> pulses{};
    size_t pulseCount = 0;

    auto pushSeg = [&](const uint32_t dur, const uint8_t lvl) {
        if (dur == 0)
            return;
        if (pulseCount > 0 && pulses[pulseCount - 1].lvl == lvl) {
            pulses[pulseCount - 1].dur += dur;
        } else if (pulseCount < pulses.size()) {
            pulses[pulseCount++] = {.dur = dur, .lvl = lvl};
        }
    };

    for (size_t i = 0; i < txCount; ++i) {
        pushSeg(tx[i].duration0, static_cast<uint8_t>(tx[i].level0));
        pushSeg(tx[i].duration1, static_cast<uint8_t>(tx[i].level1));
    }

    if (pulseCount == 0)
        return 0;

    const bool hasTrailingIdleStop = (pulses[pulseCount - 1].lvl == RmtCodecTestPeer::lvlIdle() &&
                                      pulses[pulseCount - 1].dur >= RmtCodecTestPeer::idleThreshUs());

    for (size_t i = 0; i < pulseCount; ++i) {
        if (hasTrailingIdleStop && i + 1 == pulseCount) {
            if (!explicitIdleStop) {
                pulses[i].dur = 0;
            }
            break;
        }
        const int32_t delta = (pulses[i].lvl == RmtCodecTestPeer::lvlActive()) ? activeDeltaUs : -activeDeltaUs;
        const int32_t adjusted = static_cast<int32_t>(pulses[i].dur) + delta;
        pulses[i].dur = static_cast<uint32_t>(std::max<int32_t>(1, adjusted));
    }

    size_t rxCount = 0;
    for (size_t i = 0; i < pulseCount && rxCount < rxCap; i += 2) {
        const uint32_t d0 = pulses[i].dur;
        const uint8_t l0 = pulses[i].lvl;
        const uint32_t d1 = (i + 1 < pulseCount) ? pulses[i + 1].dur : 0U;
        const uint8_t l1 = (i + 1 < pulseCount) ? pulses[i + 1].lvl : RmtCodecTestPeer::lvlIdle();
        rxOut[rxCount++] = RmtCodecTestPeer::sym(d0, l0, d1, l1);
    }
    return rxCount;
}

} // namespace

static void test_manchester_16bit_roundtrip() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    PhyCapture cap{};
    phy->setFrameCallback(capturePhyFrame, &cap);

    RmtCodecTestPeer::decode(*phy, nullptr, 0);
    TEST_ASSERT_EQUAL_UINT32(0, cap.count);

    const uint32_t patterns[] = {0x0000U, 0xFFFFU, 0xAAAAU, 0x5555U, 0x0001U, 0xFFFEU, 0x0A1BU};
    rmt_symbol_word_t rxSyms[64]{};

    uint32_t expectedRx = 0;
    for (const uint32_t data : patterns) {
        const size_t txCount = RmtCodecTestPeer::encode(*phy, data, 16);
        TEST_ASSERT_EQUAL_UINT32(18, txCount);

        const size_t rxCount = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), txCount, rxSyms, 64, 0, false);
        cap = {};
        RmtCodecTestPeer::decode(*phy, rxSyms, rxCount);

        TEST_ASSERT_EQUAL_UINT32(1, cap.count);
        TEST_ASSERT_EQUAL(DaliFrameType::Forward16, cap.frame.type);
        TEST_ASSERT_EQUAL_UINT8(16, cap.frame.bits);
        TEST_ASSERT_EQUAL_HEX32(data, cap.frame.data);
        expectedRx++;
    }

    const size_t txCount = RmtCodecTestPeer::encode(*phy, 0x0001U, 16);
    const size_t rxCount = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), txCount, rxSyms, 64, 0, true);
    cap = {};
    RmtCodecTestPeer::decode(*phy, rxSyms, rxCount);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Forward16, cap.frame.type);
    TEST_ASSERT_EQUAL_HEX32(0x0001U, cap.frame.data);
    expectedRx++;

    TEST_ASSERT_EQUAL_UINT32(expectedRx, phy->getStats().rxFrames);
}

static void test_manchester_24bit_roundtrip() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    PhyCapture cap{};
    phy->setFrameCallback(capturePhyFrame, &cap);

    const uint32_t patterns[] = {0x000000U, 0xFFFFFFU, 0xAAAAAAU, 0x555555U, 0xC10300U, 0x000001U};
    rmt_symbol_word_t rxSyms[64]{};

    for (const uint32_t data : patterns) {
        const size_t txCount = RmtCodecTestPeer::encode(*phy, data, 24);
        TEST_ASSERT_EQUAL_UINT32(26, txCount);

        const size_t rxCount = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), txCount, rxSyms, 64, 0, false);
        cap = {};
        RmtCodecTestPeer::decode(*phy, rxSyms, rxCount);

        TEST_ASSERT_EQUAL_UINT32(1, cap.count);
        TEST_ASSERT_EQUAL(DaliFrameType::Forward24, cap.frame.type);
        TEST_ASSERT_EQUAL_UINT8(24, cap.frame.bits);
        TEST_ASSERT_EQUAL_HEX32(data, cap.frame.data);
    }
}

static void test_manchester_backward8_and_trailing_one_merge() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    PhyCapture cap{};
    phy->setFrameCallback(capturePhyFrame, &cap);

    constexpr uint32_t te = RmtCodecTestPeer::teUs();
    constexpr uint8_t idle = RmtCodecTestPeer::lvlIdle();
    constexpr uint8_t act = RmtCodecTestPeer::lvlActive();

    // Trailing IDLE half of last '1' bit merges into stop timeout (dur=0)
    rmt_symbol_word_t backFF[9]{};
    for (int i = 0; i < 8; ++i) {
        backFF[i] = RmtCodecTestPeer::sym(te, act, te, idle);
    }
    backFF[8] = RmtCodecTestPeer::sym(te, act, 0, idle);

    RmtCodecTestPeer::decode(*phy, backFF, 9);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Backward8, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT8(8, cap.frame.bits);
    TEST_ASSERT_EQUAL_HEX32(0xFFU, cap.frame.data);

    rmt_symbol_word_t back00[9]{};
    back00[0] = RmtCodecTestPeer::sym(te, act, te * 2, idle);
    for (int i = 1; i < 8; ++i) {
        back00[i] = RmtCodecTestPeer::sym(te, act, te, idle);
    }
    back00[8] = RmtCodecTestPeer::sym(te, act, 0, idle);

    cap = {};
    RmtCodecTestPeer::decode(*phy, back00, 9);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Backward8, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT8(8, cap.frame.bits);
    TEST_ASSERT_EQUAL_HEX32(0x00U, cap.frame.data);

    rmt_symbol_word_t rxSyms[64]{};
    const size_t txCount = RmtCodecTestPeer::encode(*phy, 0xA5U, 8);
    const size_t rxCount = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), txCount, rxSyms, 64, 0, true);
    cap = {};
    RmtCodecTestPeer::decode(*phy, rxSyms, rxCount);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Backward8, cap.frame.type);
    TEST_ASSERT_EQUAL_HEX32(0xA5U, cap.frame.data);
}

static void test_manchester_timing_asymmetry_tolerance() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    PhyCapture cap{};
    phy->setFrameCallback(capturePhyFrame, &cap);

    rmt_symbol_word_t rxSyms[64]{};
    const int32_t deltas[] = {-65, +65, -83, +83};

    for (const int32_t delta : deltas) {
        const size_t tx16 = RmtCodecTestPeer::encode(*phy, 0xA55AU, 16);
        const size_t rx16 = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), tx16, rxSyms, 64, delta, false);
        cap = {};
        RmtCodecTestPeer::decode(*phy, rxSyms, rx16);
        TEST_ASSERT_EQUAL_UINT32(1, cap.count);
        TEST_ASSERT_EQUAL(DaliFrameType::Forward16, cap.frame.type);
        TEST_ASSERT_EQUAL_HEX32(0xA55AU, cap.frame.data);

        const size_t tx24 = RmtCodecTestPeer::encode(*phy, 0xC103FFU, 24);
        const size_t rx24 = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), tx24, rxSyms, 64, delta, false);
        cap = {};
        RmtCodecTestPeer::decode(*phy, rxSyms, rx24);
        TEST_ASSERT_EQUAL_UINT32(1, cap.count);
        TEST_ASSERT_EQUAL(DaliFrameType::Forward24, cap.frame.type);
        TEST_ASSERT_EQUAL_HEX32(0xC103FFU, cap.frame.data);

        const size_t tx8 = RmtCodecTestPeer::encode(*phy, 0x5AU, 8);
        const size_t rx8 = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), tx8, rxSyms, 64, delta, false);
        cap = {};
        RmtCodecTestPeer::decode(*phy, rxSyms, rx8);
        TEST_ASSERT_EQUAL_UINT32(1, cap.count);
        TEST_ASSERT_EQUAL(DaliFrameType::Backward8, cap.frame.type);
        TEST_ASSERT_EQUAL_HEX32(0x5AU, cap.frame.data);
    }
}

static void test_manchester_glitch_noise_and_violation_collision() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    PhyCapture cap{};
    phy->setFrameCallback(capturePhyFrame, &cap);

    constexpr uint32_t te = RmtCodecTestPeer::teUs();
    constexpr uint32_t glitchDur = RmtCodecTestPeer::glitchLimitUs() - 50U;
    constexpr uint8_t idle = RmtCodecTestPeer::lvlIdle();
    constexpr uint8_t act = RmtCodecTestPeer::lvlActive();

    const rmt_symbol_word_t glitchSyms[2] = {
        RmtCodecTestPeer::sym(glitchDur, act, te, idle),
        RmtCodecTestPeer::sym(te, act, 0, idle),
    };
    RmtCodecTestPeer::decode(*phy, glitchSyms, 2);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::NoiseCorrupted, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT32(1, phy->getStats().noiseCorrupted);

    const rmt_symbol_word_t shortSyms[3] = {
        RmtCodecTestPeer::sym(te, act, te, idle),
        RmtCodecTestPeer::sym(te, act, te, idle),
        RmtCodecTestPeer::sym(te, act, 0, idle),
    };
    cap = {};
    RmtCodecTestPeer::decode(*phy, shortSyms, 3);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::NoiseCorrupted, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT32(2, phy->getStats().noiseCorrupted);

    const rmt_symbol_word_t stuckActive[1] = {
        RmtCodecTestPeer::sym(te * 3, act, 0, idle),
    };
    cap = {};
    RmtCodecTestPeer::decode(*phy, stuckActive, 1);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::NoiseCorrupted, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT32(3, phy->getStats().noiseCorrupted);

    const rmt_symbol_word_t idleOnly[1] = {
        RmtCodecTestPeer::sym(te * 2, idle, 0, idle),
    };
    cap = {};
    RmtCodecTestPeer::decode(*phy, idleOnly, 1);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::NoiseCorrupted, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT32(4, phy->getStats().noiseCorrupted);

    rmt_symbol_word_t rxSyms[64]{};
    const size_t tx12 = RmtCodecTestPeer::encode(*phy, 0x0ABCU, 12);
    const size_t rx12 = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), tx12, rxSyms, 64, 0, false);
    cap = {};
    RmtCodecTestPeer::decode(*phy, rxSyms, rx12);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::NoiseCorrupted, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT8(12, cap.frame.bits);
    TEST_ASSERT_EQUAL_UINT32(5, phy->getStats().noiseCorrupted);

    // IDLE->IDLE at bit 0
    rmt_symbol_word_t badIdle[10]{};
    badIdle[0] = RmtCodecTestPeer::sym(te, act, te, idle);
    badIdle[1] = RmtCodecTestPeer::sym(te * 2, idle, te, act);
    for (int i = 2; i < 9; ++i) {
        badIdle[i] = RmtCodecTestPeer::sym(te, idle, te, act);
    }
    badIdle[9] = RmtCodecTestPeer::sym(te, idle, 0, idle);

    cap = {};
    RmtCodecTestPeer::decode(*phy, badIdle, 10);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Collision, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT32(1, phy->getStats().collisions);

    // ACTIVE->ACTIVE at bit 0
    rmt_symbol_word_t badActive[10]{};
    badActive[0] = RmtCodecTestPeer::sym(te, act, te, idle);
    badActive[1] = RmtCodecTestPeer::sym(te * 2, act, te, idle);
    for (int i = 2; i < 9; ++i) {
        badActive[i] = RmtCodecTestPeer::sym(te, act, te, idle);
    }
    badActive[9] = RmtCodecTestPeer::sym(te, act, 0, idle);

    cap = {};
    RmtCodecTestPeer::decode(*phy, badActive, 10);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Collision, cap.frame.type);
    TEST_ASSERT_EQUAL_UINT32(2, phy->getStats().collisions);
}

static void test_manchester_tx_echo_success_and_collision() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    PhyCapture cap{};
    phy->setFrameCallback(capturePhyFrame, &cap);

    rmt_symbol_word_t rxSyms[64]{};

    const size_t tx16 = RmtCodecTestPeer::encode(*phy, 0x0A10U, 16);
    const size_t rx16 = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), tx16, rxSyms, 64, 0, false);

    RmtCodecTestPeer::setTxEchoExpectation(*phy, 0x0A10U, 16);
    RmtCodecTestPeer::decode(*phy, rxSyms, rx16);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::TxEchoSuccess, cap.frame.type);
    TEST_ASSERT_EQUAL_HEX32(0x0A10U, cap.frame.data);
    TEST_ASSERT_EQUAL_UINT8(16, cap.frame.bits);
    TEST_ASSERT_FALSE(RmtCodecTestPeer::isTxEchoActive(*phy));
    TEST_ASSERT_EQUAL_UINT32(0, phy->getStats().rxFrames);
    TEST_ASSERT_EQUAL_UINT32(0, phy->getStats().collisions);

    const size_t txBad = RmtCodecTestPeer::encode(*phy, 0x0A11U, 16);
    const size_t rxBad = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), txBad, rxSyms, 64, 0, false);

    cap = {};
    RmtCodecTestPeer::setTxEchoExpectation(*phy, 0x0A10U, 16);
    RmtCodecTestPeer::decode(*phy, rxSyms, rxBad);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Collision, cap.frame.type);
    TEST_ASSERT_FALSE(RmtCodecTestPeer::isTxEchoActive(*phy));
    TEST_ASSERT_EQUAL_UINT32(1, phy->getStats().collisions);

    const size_t tx24 = RmtCodecTestPeer::encode(*phy, 0x000A10U, 24);
    const size_t rx24 = txToRxWireSymbols(RmtCodecTestPeer::txBuf(*phy), tx24, rxSyms, 64, 0, false);

    cap = {};
    RmtCodecTestPeer::setTxEchoExpectation(*phy, 0x0A10U, 16);
    RmtCodecTestPeer::decode(*phy, rxSyms, rx24);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::Collision, cap.frame.type);
    TEST_ASSERT_FALSE(RmtCodecTestPeer::isTxEchoActive(*phy));
    TEST_ASSERT_EQUAL_UINT32(2, phy->getStats().collisions);

    constexpr uint32_t glitchDur = RmtCodecTestPeer::glitchLimitUs() - 50U;
    const rmt_symbol_word_t glitch[1] = {
        RmtCodecTestPeer::sym(glitchDur, RmtCodecTestPeer::lvlActive(), 0, RmtCodecTestPeer::lvlIdle()),
    };
    cap = {};
    RmtCodecTestPeer::setTxEchoExpectation(*phy, 0x0A10U, 16);
    RmtCodecTestPeer::decode(*phy, glitch, 1);
    TEST_ASSERT_EQUAL_UINT32(1, cap.count);
    TEST_ASSERT_EQUAL(DaliFrameType::NoiseCorrupted, cap.frame.type);
    TEST_ASSERT_FALSE(RmtCodecTestPeer::isTxEchoActive(*phy));
}

void run_dali_codec_tests() {
    RUN_TEST(test_manchester_16bit_roundtrip);
    RUN_TEST(test_manchester_24bit_roundtrip);
    RUN_TEST(test_manchester_backward8_and_trailing_one_merge);
    RUN_TEST(test_manchester_timing_asymmetry_tolerance);
    RUN_TEST(test_manchester_glitch_noise_and_violation_collision);
    RUN_TEST(test_manchester_tx_echo_success_and_collision);
}