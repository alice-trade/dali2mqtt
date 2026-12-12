// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <unity.h>
#include <array>
#include "system/SystemScheduler.hxx"
#include "system/SystemControls.hxx"
#include "system/OtaService.hxx"

using namespace daliMQTT;

static void test_system_scheduler_precision() {
    SystemScheduler scheduler;

    int telemCount = 0;
    int busHealthCount = 0;

    scheduler.setTelemetryCallback([](void* ctx) { (*static_cast<int*>(ctx))++; }, &telemCount, 60);
    scheduler.setBusHealthCallback([](void* ctx) { (*static_cast<int*>(ctx))++; }, &busHealthCount, 10);

    scheduler.tick(0);
    TEST_ASSERT_EQUAL_INT(0, telemCount);
    TEST_ASSERT_EQUAL_INT(0, busHealthCount);

    scheduler.tick(10);
    TEST_ASSERT_EQUAL_INT(0, telemCount);
    TEST_ASSERT_EQUAL_INT(1, busHealthCount);

    scheduler.tick(15);
    TEST_ASSERT_EQUAL_INT(0, telemCount);
    TEST_ASSERT_EQUAL_INT(1, busHealthCount);

    scheduler.tick(20);
    TEST_ASSERT_EQUAL_INT(0, telemCount);
    TEST_ASSERT_EQUAL_INT(2, busHealthCount);

    scheduler.tick(59);
    TEST_ASSERT_EQUAL_INT(0, telemCount);

    scheduler.tick(60);
    TEST_ASSERT_EQUAL_INT(1, telemCount);
}

static void test_ota_validation_helpers() {
    std::array<uint8_t, 32> digest{};
    TEST_ASSERT_TRUE(OtaService::parseHexSha256(
        "0123456789abcdefABCDEF01234567890123456789abcdefABCDEF0123456789", digest));
    TEST_ASSERT_EQUAL_HEX8(0x01, digest[0]);
    TEST_ASSERT_EQUAL_HEX8(0x23, digest[1]);
    TEST_ASSERT_EQUAL_HEX8(0xAB, digest[8]);
    TEST_ASSERT_EQUAL_HEX8(0x89, digest[31]);

    TEST_ASSERT_FALSE(OtaService::parseHexSha256("1234", digest));
    TEST_ASSERT_FALSE(OtaService::parseHexSha256(
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", digest));

    TEST_ASSERT_TRUE(OtaService::isValidHttpUrl("http://192.168.1.10:8000/daliMQTT.bin"));
    TEST_ASSERT_TRUE(OtaService::isValidHttpUrl("https://example.com/fw.bin"));
    TEST_ASSERT_FALSE(OtaService::isValidHttpUrl("ftp://example.com/fw.bin"));
    TEST_ASSERT_FALSE(OtaService::isValidHttpUrl("http://192.168.1.10/fw.bin\r\nX-Test: 1"));
    TEST_ASSERT_FALSE(OtaService::isValidHttpUrl("http://192.168.1.10/my fw.bin"));
    TEST_ASSERT_FALSE(OtaService::isValidHttpUrl("http://"));
    TEST_ASSERT_FALSE(OtaService::isValidHttpUrl(""));
}

static void test_ota_session_state_guards() {
    OtaService ota;
    TEST_ASSERT_FALSE(ota.isUpdating());
    TEST_ASSERT_EQUAL(OtaStatus::Idle, ota.getStatus());

    const uint8_t dummy[16]{};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota.writeChunk(dummy, sizeof(dummy)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota.finishSession(false));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ota.beginSession(64));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, ota.beginSession(16U * 1024U * 1024U));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ota.beginSession(4096, "bad_sha256"));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ota.startFromUrl("ftp://invalid/fw.bin"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ota.startFromUrl("http://127.0.0.1/fw.bin", "short"));

    const auto snap = ota.getSnapshot();
    TEST_ASSERT_FALSE(snap.runningPartition.empty());
}

static void test_syslog_packet_framing() {
    constexpr char expectedHeader[] = "<14>dalimqtt: ";
    const char* rawLog = "DALI Light 5 Level Changed to 180\n\r";

    size_t len = strlen(rawLog);
    while (len > 0 && (rawLog[len - 1] == '\n' || rawLog[len - 1] == '\r')) {
        len--;
    }

    char packetBuf[128];
    const int headerLen = snprintf(packetBuf, sizeof(packetBuf), "%s", expectedHeader);
    memcpy(packetBuf + headerLen, rawLog, len);
    packetBuf[headerLen + len] = '\0';

    TEST_ASSERT_EQUAL_STRING("<14>dalimqtt: DALI Light 5 Level Changed to 180", packetBuf);
}

void run_system_services_and_ota_tests() {
    RUN_TEST(test_system_scheduler_precision);
    RUN_TEST(test_ota_validation_helpers);
    RUN_TEST(test_ota_session_state_guards);
    RUN_TEST(test_syslog_packet_framing);
}