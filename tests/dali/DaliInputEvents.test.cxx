// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dali/DaliBusEngine.hxx"
#include "dali/DaliDeviceRegistry.hxx"
#include "dali/DaliFrame.hxx"
#include "dali/DaliInputEvent.hxx"
#include "dali/RmtDaliTransceiver.hxx"
#include "utils/NvsHandle.hxx"
#include <memory>
#include <unity.h>

using namespace daliMQTT;

static InputDeviceEvent s_lastEvent{};
static bool s_eventFired = false;

static void testInputCallback(const InputDeviceEvent& ev, void*) {
    s_lastEvent = ev;
    s_eventFired = true;
}

static std::unique_ptr<RmtDaliTransceiver> s_phy;
static std::unique_ptr<DaliBusEngine> s_bus;
static std::unique_ptr<DaliDeviceRegistry> s_registry;

static void setup_input_registry() {
    s_phy = std::make_unique<RmtDaliTransceiver>();
    s_bus = std::make_unique<DaliBusEngine>(*s_phy, 0);
    s_registry = std::make_unique<DaliDeviceRegistry>(*s_bus);
    s_registry->init();
    s_registry->setInputEventCallback(testInputCallback, nullptr);
    s_eventFired = false;
    s_lastEvent = {};
}

static void test_input_frame_ignore_commands() {
    setup_input_registry();

    const uint32_t cmdFrame = (0x01UL << 16) | 0x1234;
    const DaliRawFrame rawFrame{.data = cmdFrame, .bits = 24, .type = DaliFrameType::Forward24};

    s_registry->processInputDeviceFrame(rawFrame);
    TEST_ASSERT_FALSE(s_eventFired);
}

static void test_input_frame_short_addr_type_scheme() {
    setup_input_registry();

    const uint32_t raw = (15UL << 17) | (4UL << 10) | 0x0123;
    const DaliRawFrame rawFrame{.data = raw, .bits = 24, .type = DaliFrameType::Forward24};

    s_registry->processInputDeviceFrame(rawFrame);

    TEST_ASSERT_TRUE(s_eventFired);
    TEST_ASSERT_TRUE(s_lastEvent.addressType == InputAddressType::Short);
    TEST_ASSERT_EQUAL_UINT8(15, s_lastEvent.shortAddress);
    TEST_ASSERT_EQUAL_UINT8(4, s_lastEvent.instanceType);
    TEST_ASSERT_EQUAL_UINT8(0, s_lastEvent.instanceNumber);
    TEST_ASSERT_EQUAL_UINT16(0x0123, s_lastEvent.eventCode);
}

static void test_input_frame_short_addr_number_scheme() {
    setup_input_registry();

    const uint32_t raw = (8UL << 17) | (1UL << 15) | (2UL << 10) | 0x0055;
    const DaliRawFrame rawFrame{.data = raw, .bits = 24, .type = DaliFrameType::Forward24};

    s_registry->processInputDeviceFrame(rawFrame);

    TEST_ASSERT_TRUE(s_eventFired);
    TEST_ASSERT_TRUE(s_lastEvent.addressType == InputAddressType::Short);
    TEST_ASSERT_EQUAL_UINT8(8, s_lastEvent.shortAddress);
    TEST_ASSERT_EQUAL_UINT8(0, s_lastEvent.instanceType);
    TEST_ASSERT_EQUAL_UINT8(2, s_lastEvent.instanceNumber);
    TEST_ASSERT_EQUAL_UINT16(0x0055, s_lastEvent.eventCode);
}

static void test_input_frame_group_scheme() {
    setup_input_registry();

    const uint32_t raw = (1UL << 23) | (5UL << 17) | (3UL << 10) | 0x0001;
    const DaliRawFrame rawFrame{.data = raw, .bits = 24, .type = DaliFrameType::Forward24};

    s_registry->processInputDeviceFrame(rawFrame);

    TEST_ASSERT_TRUE(s_eventFired);
    TEST_ASSERT_TRUE(s_lastEvent.addressType == InputAddressType::Group);
    TEST_ASSERT_EQUAL_UINT8(5, s_lastEvent.shortAddress);
    TEST_ASSERT_EQUAL_UINT8(3, s_lastEvent.instanceType);
}

static void test_input_frame_reject_non_event_scheme() {
    setup_input_registry();

    const uint32_t raw = (1UL << 23) | (1UL << 22) | (1UL << 15) | (1UL << 10) | 0x0002;
    const DaliRawFrame rawFrame{.data = raw, .bits = 24, .type = DaliFrameType::Forward24};

    s_registry->processInputDeviceFrame(rawFrame);

    TEST_ASSERT_FALSE(s_eventFired);
}

static void test_input_frame_resolves_registered_long_address() {
    {
        const NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
        TEST_ASSERT_TRUE(static_cast<bool>(nvs));

        AddressMapBlobItem items[2]{};
        // ControlGear and InputDevice share SA=15 in separate address spaces
        items[0].longAddress = 0x112233;
        items[0].internalAddress = DaliInternalAddr(0, 15).value;
        items[0].isInput = false;

        items[1].longAddress = 0xABCDEF;
        items[1].internalAddress = DaliInternalAddr(0, 15).value;
        items[1].isInput = true;

        TEST_ASSERT_EQUAL(ESP_OK, nvs_set_blob(nvs.get(), "addr_map", items, sizeof(items)));
        TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(nvs.get()));
    }

    setup_input_registry();

    const uint32_t rawKnown = (15UL << 17) | (4UL << 10) | 0x0081;
    s_registry->processInputDeviceFrame(DaliRawFrame{.data = rawKnown, .bits = 24, .type = DaliFrameType::Forward24});
    TEST_ASSERT_TRUE(s_eventFired);
    TEST_ASSERT_EQUAL_HEX32(0xABCDEF, s_lastEvent.longAddress);

    s_eventFired = false;
    s_lastEvent = {};
    const uint32_t rawUnknown = (16UL << 17) | (4UL << 10) | 0x0081;
    s_registry->processInputDeviceFrame(DaliRawFrame{.data = rawUnknown, .bits = 24, .type = DaliFrameType::Forward24});
    TEST_ASSERT_TRUE(s_eventFired);
    TEST_ASSERT_EQUAL_HEX32(InvalidLongAddr, s_lastEvent.longAddress);

    const NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
    if (nvs) {
        nvs_erase_all(nvs.get());
        nvs_commit(nvs.get());
    }
}

void run_dali_input_events_tests() {
    RUN_TEST(test_input_frame_ignore_commands);
    RUN_TEST(test_input_frame_short_addr_type_scheme);
    RUN_TEST(test_input_frame_short_addr_number_scheme);
    RUN_TEST(test_input_frame_group_scheme);
    RUN_TEST(test_input_frame_reject_non_event_scheme);
    RUN_TEST(test_input_frame_resolves_registered_long_address);

    s_registry.reset();
    s_bus.reset();
    s_phy.reset();
}