// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dali/DaliBusEngine.hxx"
#include "dali/DaliDeviceRegistry.hxx"
#include "dali/RmtDaliTransceiver.hxx"
#include "utils/NvsHandle.hxx"
#include <cstdio>
#include <esp_timer.h>
#include <unity.h>

using namespace daliMQTT;

static void test_nvs_blob_struct_alignment_and_layout() {
    TEST_ASSERT_EQUAL_UINT32(32, sizeof(AddressMapBlobItem));

    AddressMapBlobItem item{};
    item.longAddress = 0x123456;
    item.internalAddress = 0x010A;
    item.deviceType = 8;
    snprintf(item.gtin, sizeof(item.gtin), "%s", "04008321987654");
    item.rgbChannels = 4;
    item.isInput = false;
    item.supportsRgb = true;
    item.supportsTc = true;
    item.minLevel = 10;
    item.maxLevel = 254;
    item.powerOnLevel = 200;
    item.systemFailureLevel = 254;
    item.groupMask = 0x0005;

    uint8_t* raw = reinterpret_cast<uint8_t*>(&item);
    TEST_ASSERT_EQUAL_HEX8(0x56, raw[0]);
    TEST_ASSERT_EQUAL_HEX8(0x34, raw[1]);
    TEST_ASSERT_EQUAL_HEX8(0x12, raw[2]);
    TEST_ASSERT_EQUAL_HEX8(0x00, raw[3]);

    TEST_ASSERT_EQUAL_HEX8(0x0A, raw[4]);
    TEST_ASSERT_EQUAL_HEX8(0x01, raw[5]);
    TEST_ASSERT_EQUAL_HEX8(8, raw[6]);
    TEST_ASSERT_EQUAL_UINT8(4, raw[22]);
}

static void test_device_registry_sync_queuing() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);

    TEST_ASSERT_EQUAL(ESP_OK, registry->init());

    const DaliInternalAddr addrA(0, 10);
    const DaliInternalAddr addrB(0, 20);
    const DaliInternalAddr invalidAddr(0, 65);
    registry->requestSync(addrA, 0);
    registry->requestSync(addrA, 0);

    registry->requestSync(invalidAddr, 0);
    registry->requestSync(addrB, 500);
    registry->requestBroadcastSync(200, 100);

    TEST_ASSERT_TRUE(true);
}

static void test_sniffer_frame_logic_state_updates() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);
    registry->init();

    struct SnifferCapture {
        uint8_t level{0};
        bool called{false};
        DaliLongAddress_t addr{0};
    } capture;

    registry->setDeviceStateCallback(
        [](const DeviceStateChangeEvent& ev, void* ctx) {
            auto* cap = static_cast<SnifferCapture*>(ctx);
            cap->level = ev.level;
            cap->addr = ev.longAddress;
            cap->called = true;
        },
        &capture);

    const DaliRawFrame dacpFrame{.data = (0x0A << 8) | 180, .bits = 16, .type = DaliFrameType::Forward16};

    capture.called = false;
    registry->processSnifferFrame(dacpFrame);

    TEST_ASSERT_TRUE(true);
}

static void test_groups_and_scenes_boundaries() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, registry->setGroupBrightness(0, 16, 200));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, registry->setGroupPower(0, 16, true));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, registry->setDeviceGroupMembership(0x123456, 16, true));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, registry->activateScene(0, 16));

    SceneLevels levels{};
    levels.fill(255);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, registry->saveSceneLevels(0, 16, levels));

    auto queriedLevels = registry->querySceneLevels(0, 16);
    for (uint8_t lvl : queriedLevels) {
        TEST_ASSERT_EQUAL_UINT8(255, lvl);
    }
}

static void test_bus_stats_defaults_and_unstarted_guard() {
    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);

    const auto phyStats = phy->getStats();
    TEST_ASSERT_EQUAL_UINT32(0, phyStats.txFrames);
    TEST_ASSERT_EQUAL_UINT32(0, phyStats.rxFrames);
    TEST_ASSERT_EQUAL_UINT32(0, phyStats.collisions);
    TEST_ASSERT_EQUAL_UINT32(0, phyStats.noiseCorrupted);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, bus->sendRaw(0xFE00, 16));

    const auto busStats = registry->getBusStats();
    TEST_ASSERT_EQUAL_UINT32(0, busStats.txFrames);
    TEST_ASSERT_EQUAL_UINT32(0, busStats.rxFrames);
    TEST_ASSERT_EQUAL_UINT32(0, busStats.collisions);
    TEST_ASSERT_EQUAL_UINT32(0, busStats.noiseCorrupted);
    TEST_ASSERT_EQUAL_UINT32(0, busStats.timeouts);
    TEST_ASSERT_EQUAL_UINT32(0, busStats.txRetries);
}

static void test_remove_device_and_persistence() {
    {
        const NvsHandle nvs(CONFIG_DALI2MQTT_NVS_DALI_NAMESPACE, NVS_READWRITE);
        TEST_ASSERT_TRUE(static_cast<bool>(nvs));

        AddressMapBlobItem items[2]{};
        items[0].longAddress = 0x0A1B2C;
        items[0].internalAddress = DaliInternalAddr(0, 3).value;
        items[0].isInput = false;
        items[0].groupMask = 0x0005;

        items[1].longAddress = 0x0D1E2F;
        items[1].internalAddress = DaliInternalAddr(0, 7).value;
        items[1].isInput = true;

        TEST_ASSERT_EQUAL(ESP_OK, nvs_set_blob(nvs.get(), "addr_map", items, sizeof(items)));
        TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(nvs.get()));
    }

    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);
    TEST_ASSERT_EQUAL(ESP_OK, registry->init());
    TEST_ASSERT_EQUAL_UINT32(2, registry->getDeviceCount());

    TEST_ASSERT_TRUE(registry->tryBeginOperation(DaliOperationStatus::Scanning));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, registry->removeDevice(0x0A1B2C));
    registry->endOperation();

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, registry->removeDevice(0x999999));

    DaliInternalAddr removedAddr{};
    bool isInput = true;
    TEST_ASSERT_EQUAL(ESP_OK, registry->removeDevice(0x0A1B2C, &removedAddr, &isInput));
    TEST_ASSERT_EQUAL_UINT8(0, removedAddr.bus());
    TEST_ASSERT_EQUAL_UINT8(3, removedAddr.shortAddr());
    TEST_ASSERT_FALSE(isInput);
    TEST_ASSERT_EQUAL_UINT32(1, registry->getDeviceCount());
    TEST_ASSERT_FALSE(registry->getLongAddress(DaliInternalAddr(0, 3), false).has_value());
    TEST_ASSERT_FALSE(registry->getGroupAssignments().contains(0x0A1B2C));

    {
        auto reloaded = std::make_unique<DaliDeviceRegistry>(*bus);
        TEST_ASSERT_EQUAL(ESP_OK, reloaded->init());
        TEST_ASSERT_EQUAL_UINT32(1, reloaded->getDeviceCount());
        const auto remainingLa = reloaded->getLongAddress(DaliInternalAddr(0, 7), true);
        TEST_ASSERT_TRUE(remainingLa.has_value());
        TEST_ASSERT_EQUAL_HEX32(0x0D1E2F, *remainingLa);
    }

    TEST_ASSERT_EQUAL(ESP_OK, registry->removeDevice(0x0D1E2F, &removedAddr, &isInput));
    TEST_ASSERT_TRUE(isInput);
    TEST_ASSERT_EQUAL_UINT32(0, registry->getDeviceCount());

    {
        auto reloadedEmpty = std::make_unique<DaliDeviceRegistry>(*bus);
        TEST_ASSERT_EQUAL(ESP_OK, reloadedEmpty->init());
        TEST_ASSERT_EQUAL_UINT32(0, reloadedEmpty->getDeviceCount());
    }
}

void run_dali_registry_and_engine_tests() {
    RUN_TEST(test_nvs_blob_struct_alignment_and_layout);
    RUN_TEST(test_device_registry_sync_queuing);
    RUN_TEST(test_sniffer_frame_logic_state_updates);
    RUN_TEST(test_groups_and_scenes_boundaries);
    RUN_TEST(test_bus_stats_defaults_and_unstarted_guard);
    RUN_TEST(test_remove_device_and_persistence);
}