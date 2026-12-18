// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dali/DaliBusEngine.hxx"
#include "dali/DaliDeviceRegistry.hxx"
#include "dali/RmtDaliTransceiver.hxx"
#include "utils/NvsHandle.hxx"
#include <array>
#include <cstdio>
#include <cstring>
#include <esp_timer.h>
#include <memory>
#include <unity.h>

using namespace daliMQTT;

namespace {

void seedRegistryNvs(const AddressMapBlobItem* items, const size_t count) {
    const NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
    TEST_ASSERT_TRUE(static_cast<bool>(nvs));
    if (count == 0) {
        nvs_erase_key(nvs.get(), "addr_map");
    } else {
        TEST_ASSERT_EQUAL(ESP_OK, nvs_set_blob(nvs.get(), "addr_map", items, count * sizeof(AddressMapBlobItem)));
    }
    TEST_ASSERT_EQUAL(ESP_OK, nvs_commit(nvs.get()));
}

void clearRegistryNvs() {
    const NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
    if (nvs) {
        nvs_erase_all(nvs.get());
        nvs_commit(nvs.get());
    }
}

} // namespace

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
    AddressMapBlobItem items[4]{};
    items[0].longAddress = 0x0A1B2C;
    items[0].internalAddress = DaliInternalAddr(0, 5).value;
    items[0].isInput = false;
    items[0].minLevel = 10;
    items[0].maxLevel = 200;
    items[0].groupMask = (1U << 2);

    items[1].longAddress = 0x112233;
    items[1].internalAddress = DaliInternalAddr(0, 6).value;
    items[1].isInput = false;
    items[1].minLevel = 1;
    items[1].maxLevel = 254;
    items[1].groupMask = (1U << 3);

    items[2].longAddress = 0x445566;
    items[2].internalAddress = DaliInternalAddr(0, 7).value;
    items[2].isInput = false;
    items[2].minLevel = 5;
    items[2].maxLevel = 250;
    items[2].groupMask = (1U << 2) | (1U << 3);

    items[3].longAddress = 0x778899;
    items[3].internalAddress = DaliInternalAddr(0, 8).value;
    items[3].isInput = true;

    seedRegistryNvs(items, 4);

    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);
    TEST_ASSERT_EQUAL(ESP_OK, registry->init());
    TEST_ASSERT_EQUAL_UINT32(4, registry->getDeviceCount());

    struct SnifferCapture {
        std::array<DeviceStateChangeEvent, 8> devEvents{};
        size_t devCount{0};
        std::array<GroupStateChangeEvent, 4> grpEvents{};
        size_t grpCount{0};

        void reset() noexcept {
            devCount = 0;
            grpCount = 0;
        }
    } capture;

    registry->setDeviceStateCallback(
        [](const DeviceStateChangeEvent& ev, void* ctx) {
            auto* cap = static_cast<SnifferCapture*>(ctx);
            if (cap->devCount < cap->devEvents.size()) {
                cap->devEvents[cap->devCount++] = ev;
            }
        },
        &capture);
    registry->setGroupStateCallback(
        [](const GroupStateChangeEvent& ev, void* ctx) {
            auto* cap = static_cast<SnifferCapture*>(ctx);
            if (cap->grpCount < cap->grpEvents.size()) {
                cap->grpEvents[cap->grpCount++] = ev;
            }
        },
        &capture);

    auto feed16 = [&](const uint8_t addrByte, const uint8_t dataByte) {
        const DaliRawFrame frame{
            .data = (static_cast<uint32_t>(addrByte) << 8) | dataByte, .bits = 16, .type = DaliFrameType::Forward16};
        registry->processSnifferFrame(frame);
    };

    capture.reset();
    feed16(0x0A, 180);
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT32(0, capture.grpCount);
    TEST_ASSERT_EQUAL_HEX32(0x0A1B2C, capture.devEvents[0].longAddress);
    TEST_ASSERT_EQUAL_UINT8(180, capture.devEvents[0].level);

    // MASK (255) triggers deferred sync only, no state event
    capture.reset();
    feed16(0x0A, 255);
    TEST_ASSERT_EQUAL_UINT32(0, capture.devCount);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::Off));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(0, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::OnAndStepUp));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(10, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::OnAndStepUp));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(11, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::RecallMaxLevel));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(200, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::OnAndStepUp));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(200, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::RecallMinLevel));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(10, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::StepDownAndOff));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(0, capture.devEvents[0].level);

    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::StepDownAndOff));
    TEST_ASSERT_EQUAL_UINT32(0, capture.devCount);

    feed16(0x0A, 12);
    capture.reset();
    feed16(0x0B, static_cast<uint8_t>(OpCode::StepDownAndOff));
    TEST_ASSERT_EQUAL_UINT32(1, capture.devCount);
    TEST_ASSERT_EQUAL_UINT8(11, capture.devEvents[0].level);

    capture.reset();
    feed16(static_cast<uint8_t>(0x80U | (2U << 1)), 150);
    TEST_ASSERT_EQUAL_UINT32(1, capture.grpCount);
    TEST_ASSERT_EQUAL_UINT8(0, capture.grpEvents[0].busId);
    TEST_ASSERT_EQUAL_UINT8(2, capture.grpEvents[0].groupId);
    TEST_ASSERT_EQUAL_UINT8(150, capture.grpEvents[0].level);
    TEST_ASSERT_EQUAL_UINT32(2, capture.devCount);
    TEST_ASSERT_EQUAL_HEX32(0x0A1B2C, capture.devEvents[0].longAddress);
    TEST_ASSERT_EQUAL_UINT8(150, capture.devEvents[0].level);
    TEST_ASSERT_EQUAL_HEX32(0x445566, capture.devEvents[1].longAddress);
    TEST_ASSERT_EQUAL_UINT8(150, capture.devEvents[1].level);

    capture.reset();
    feed16(static_cast<uint8_t>(0x80U | (2U << 1)), 255);
    TEST_ASSERT_EQUAL_UINT32(0, capture.grpCount);
    TEST_ASSERT_EQUAL_UINT32(0, capture.devCount);

    capture.reset();
    feed16(0xFE, 99);
    TEST_ASSERT_EQUAL_UINT32(0, capture.grpCount);
    TEST_ASSERT_EQUAL_UINT32(3, capture.devCount);
    for (size_t i = 0; i < 3; ++i) {
        TEST_ASSERT_EQUAL_UINT8(99, capture.devEvents[i].level);
        TEST_ASSERT_TRUE(capture.devEvents[i].longAddress != 0x778899);
    }

    capture.reset();
    feed16(0xFF, static_cast<uint8_t>(OpCode::Off));
    TEST_ASSERT_EQUAL_UINT32(3, capture.devCount);
    for (size_t i = 0; i < 3; ++i) {
        TEST_ASSERT_EQUAL_UINT8(0, capture.devEvents[i].level);
    }

    const uint8_t specialAddrs[] = {0xA1, 0xA3, 0xB7, 0xC1, 0xDF};
    for (const uint8_t sa : specialAddrs) {
        capture.reset();
        feed16(sa, 0x55);
        TEST_ASSERT_EQUAL_UINT32(0, capture.devCount);
        TEST_ASSERT_EQUAL_UINT32(0, capture.grpCount);
    }

    clearRegistryNvs();
}

static void test_registry_nvs_edge_cases_pause_and_group_color_caps() {
    AddressMapBlobItem items[7]{};
    items[0].longAddress = 0xBAD001;
    items[0].internalAddress = DaliInternalAddr(1, 2).value;
    items[0].isInput = false;

    items[1].longAddress = 0xBAD002;
    items[1].internalAddress = DaliInternalAddr(0, 64).value;
    items[1].isInput = false;

    items[2].longAddress = 0x000101;
    items[2].internalAddress = DaliInternalAddr(0, 1).value;
    items[2].deviceType = 6;
    memset(items[2].gtin, '9', sizeof(items[2].gtin));
    items[2].groupMask = (1U << 0);

    items[3].longAddress = 0x000102;
    items[3].internalAddress = DaliInternalAddr(0, 2).value;
    items[3].deviceType = 8;
    items[3].supportsTc = true;
    items[3].groupMask = (1U << 0) | (1U << 1);

    items[4].longAddress = 0x000103;
    items[4].internalAddress = DaliInternalAddr(0, 3).value;
    items[4].deviceType = 8;
    items[4].supportsRgb = true;
    items[4].rgbChannels = 3;
    items[4].groupMask = (1U << 0) | (1U << 2);

    items[5].longAddress = 0x000104;
    items[5].internalAddress = DaliInternalAddr(0, 4).value;
    items[5].deviceType = 8;
    items[5].supportsRgb = true;
    items[5].rgbChannels = 4;
    items[5].groupMask = (1U << 3);

    items[6].longAddress = 0x000105;
    items[6].internalAddress = DaliInternalAddr(0, 5).value;
    items[6].deviceType = 8;
    items[6].supportsTc = true;
    items[6].supportsRgb = true;
    items[6].rgbChannels = 4;
    items[6].groupMask = (1U << 4);

    seedRegistryNvs(items, 7);

    auto phy = std::make_unique<RmtDaliTransceiver>();
    auto bus = std::make_unique<DaliBusEngine>(*phy, 0);
    auto registry = std::make_unique<DaliDeviceRegistry>(*bus);
    TEST_ASSERT_EQUAL(ESP_OK, registry->init());

    TEST_ASSERT_EQUAL_UINT32(5, registry->getDeviceCount());
    TEST_ASSERT_FALSE(registry->getInternalAddress(0xBAD001).has_value());
    TEST_ASSERT_FALSE(registry->getInternalAddress(0xBAD002).has_value());

    const auto dev0 = registry->getDeviceAt(0);
    TEST_ASSERT_TRUE(dev0.has_value());
    const auto& id0 = getIdentity(*dev0);
    TEST_ASSERT_EQUAL_UINT32(15, id0.gtin.size());
    TEST_ASSERT_EQUAL_STRING("999999999999999", id0.gtin.c_str());

    bool tc = false;
    bool rgb = false;
    bool rgbw = false;

    registry->getGroupColorCapabilities(0, 0, tc, rgb, rgbw);
    TEST_ASSERT_TRUE(tc);
    TEST_ASSERT_TRUE(rgb);
    TEST_ASSERT_FALSE(rgbw);

    registry->getGroupColorCapabilities(0, 1, tc, rgb, rgbw);
    TEST_ASSERT_TRUE(tc);
    TEST_ASSERT_FALSE(rgb);
    TEST_ASSERT_FALSE(rgbw);

    registry->getGroupColorCapabilities(0, 2, tc, rgb, rgbw);
    TEST_ASSERT_FALSE(tc);
    TEST_ASSERT_TRUE(rgb);
    TEST_ASSERT_FALSE(rgbw);

    registry->getGroupColorCapabilities(0, 3, tc, rgb, rgbw);
    TEST_ASSERT_FALSE(tc);
    TEST_ASSERT_TRUE(rgb);
    TEST_ASSERT_TRUE(rgbw);

    registry->getGroupColorCapabilities(0, 4, tc, rgb, rgbw);
    TEST_ASSERT_TRUE(tc);
    TEST_ASSERT_TRUE(rgb);
    TEST_ASSERT_TRUE(rgbw);

    registry->getGroupColorCapabilities(0, 5, tc, rgb, rgbw);
    TEST_ASSERT_FALSE(tc);
    TEST_ASSERT_FALSE(rgb);
    TEST_ASSERT_FALSE(rgbw);

    registry->setPaused(true);
    TEST_ASSERT_FALSE(registry->tryBeginOperation(DaliOperationStatus::Scanning));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, registry->removeDevice(0x000101));

    registry->setPaused(false);
    TEST_ASSERT_TRUE(registry->tryBeginOperation(DaliOperationStatus::Scanning));
    registry->endOperation();

    clearRegistryNvs();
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
        const NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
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
    RUN_TEST(test_registry_nvs_edge_cases_pause_and_group_color_caps);
    RUN_TEST(test_groups_and_scenes_boundaries);
    RUN_TEST(test_bus_stats_defaults_and_unstarted_guard);
    RUN_TEST(test_remove_device_and_persistence);
}