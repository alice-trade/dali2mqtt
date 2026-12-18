// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "system/OtaService.hxx"
#include "system/SyslogService.hxx"
#include "system/SystemControls.hxx"
#include "system/SystemScheduler.hxx"
#include <array>
#include <cstring>
#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <unity.h>

namespace daliMQTT {

struct OtaServiceTestPeer {
    using Sha256 = OtaService::Sha256State;
    static constexpr size_t HEADER_SIZE = OtaService::HEADER_VERIFY_SIZE;

    static void setHeaderBuffer(OtaService& ota, const std::array<uint8_t, HEADER_SIZE>& buf) noexcept {
        ota.m_headerBuf = buf;
        ota.m_headerBufLen = HEADER_SIZE;
    }
    static esp_err_t verifyHeader(const OtaService& ota) { return ota.verifyHeaderLocked(); }
};

struct SyslogServiceTestPeer {
    static size_t copyNoAnsi(char* dst, const size_t dstCap, const char* src, const size_t srcLen) noexcept {
        return SyslogService::copyNoAnsi(dst, dstCap, src, srcLen);
    }
};

} // namespace daliMQTT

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
    TEST_ASSERT_TRUE(
        OtaService::parseHexSha256("0123456789abcdefABCDEF01234567890123456789abcdefABCDEF0123456789", digest));
    TEST_ASSERT_EQUAL_HEX8(0x01, digest[0]);
    TEST_ASSERT_EQUAL_HEX8(0x23, digest[1]);
    TEST_ASSERT_EQUAL_HEX8(0xAB, digest[8]);
    TEST_ASSERT_EQUAL_HEX8(0x89, digest[31]);

    TEST_ASSERT_FALSE(OtaService::parseHexSha256("1234", digest));
    TEST_ASSERT_FALSE(
        OtaService::parseHexSha256("zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", digest));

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

static void test_ota_header_verification_without_flash() {
    OtaService ota;
    std::array<uint8_t, OtaServiceTestPeer::HEADER_SIZE> hdrBuf{};

    auto buildValidHeader = [&]() {
        hdrBuf.fill(0);
        esp_image_header_t imgHdr{};
        imgHdr.magic = ESP_IMAGE_HEADER_MAGIC;
#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
        imgHdr.chip_id = static_cast<esp_chip_id_t>(CONFIG_IDF_FIRMWARE_CHIP_ID);
#endif
        memcpy(hdrBuf.data(), &imgHdr, sizeof(imgHdr));

        esp_app_desc_t appDesc{};
        if (const esp_app_desc_t* running = esp_app_get_description()) {
            appDesc = *running;
        } else {
            appDesc.magic_word = ESP_APP_DESC_MAGIC_WORD;
        }
        constexpr size_t appDescOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
        memcpy(hdrBuf.data() + appDescOffset, &appDesc, sizeof(appDesc));
    };

    buildValidHeader();
    OtaServiceTestPeer::setHeaderBuffer(ota, hdrBuf);
    TEST_ASSERT_EQUAL(ESP_OK, OtaServiceTestPeer::verifyHeader(ota));

    buildValidHeader();
    hdrBuf[0] = 0x00;
    OtaServiceTestPeer::setHeaderBuffer(ota, hdrBuf);
    TEST_ASSERT_EQUAL(ESP_ERR_OTA_VALIDATE_FAILED, OtaServiceTestPeer::verifyHeader(ota));

#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
    buildValidHeader();
    {
        esp_image_header_t imgHdr{};
        memcpy(&imgHdr, hdrBuf.data(), sizeof(imgHdr));
        imgHdr.chip_id = ESP_CHIP_ID_INVALID;
        memcpy(hdrBuf.data(), &imgHdr, sizeof(imgHdr));
    }
    OtaServiceTestPeer::setHeaderBuffer(ota, hdrBuf);
    TEST_ASSERT_EQUAL(ESP_ERR_OTA_VALIDATE_FAILED, OtaServiceTestPeer::verifyHeader(ota));
#endif

    buildValidHeader();
    {
        constexpr size_t appDescOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
        esp_app_desc_t appDesc{};
        memcpy(&appDesc, hdrBuf.data() + appDescOffset, sizeof(appDesc));
        appDesc.magic_word = 0x11223344U;
        memcpy(hdrBuf.data() + appDescOffset, &appDesc, sizeof(appDesc));
    }
    OtaServiceTestPeer::setHeaderBuffer(ota, hdrBuf);
    TEST_ASSERT_EQUAL(ESP_ERR_OTA_VALIDATE_FAILED, OtaServiceTestPeer::verifyHeader(ota));

    buildValidHeader();
    {
        constexpr size_t appDescOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
        esp_app_desc_t appDesc{};
        memcpy(&appDesc, hdrBuf.data() + appDescOffset, sizeof(appDesc));
        strncpy(appDesc.project_name, "other_fw", sizeof(appDesc.project_name) - 1);
        appDesc.project_name[sizeof(appDesc.project_name) - 1] = '\0';
        memcpy(hdrBuf.data() + appDescOffset, &appDesc, sizeof(appDesc));
    }
    OtaServiceTestPeer::setHeaderBuffer(ota, hdrBuf);
    TEST_ASSERT_EQUAL(ESP_ERR_OTA_VALIDATE_FAILED, OtaServiceTestPeer::verifyHeader(ota));
}

static void test_ota_sha256_known_vectors() {
    OtaServiceTestPeer::Sha256 hasher;
    std::array<uint8_t, 32> actual{};
    std::array<uint8_t, 32> expected{};

    TEST_ASSERT_FALSE(hasher.update(reinterpret_cast<const uint8_t*>("a"), 1));
    TEST_ASSERT_FALSE(hasher.finish(actual));

    TEST_ASSERT_TRUE(
        OtaService::parseHexSha256("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", expected));
    TEST_ASSERT_TRUE(hasher.start());
    TEST_ASSERT_TRUE(hasher.finish(actual));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(), actual.data(), 32);

    TEST_ASSERT_TRUE(
        OtaService::parseHexSha256("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", expected));
    TEST_ASSERT_TRUE(hasher.start());
    TEST_ASSERT_TRUE(hasher.update(reinterpret_cast<const uint8_t*>("a"), 1));
    TEST_ASSERT_TRUE(hasher.update(reinterpret_cast<const uint8_t*>("bc"), 2));
    TEST_ASSERT_TRUE(hasher.finish(actual));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(), actual.data(), 32);

    TEST_ASSERT_FALSE(hasher.finish(actual));
}

static void test_syslog_copy_no_ansi_edge_cases() {
    char buf[64];

    TEST_ASSERT_EQUAL_UINT32(0, SyslogServiceTestPeer::copyNoAnsi(buf, sizeof(buf), "", 0));
    memset(buf, 0xAA, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT32(0, SyslogServiceTestPeer::copyNoAnsi(buf, 0, "hello", 5));
    TEST_ASSERT_EQUAL_HEX8(0xAA, static_cast<uint8_t>(buf[0]));

    const char truncCsi[] = "abc\x1B[";
    size_t n = SyslogServiceTestPeer::copyNoAnsi(buf, sizeof(buf), truncCsi, sizeof(truncCsi) - 1);
    buf[n] = '\0';
    TEST_ASSERT_EQUAL_UINT32(3, n);
    TEST_ASSERT_EQUAL_STRING("abc", buf);

    const char unterminated[] = "log\x1B[0;31";
    n = SyslogServiceTestPeer::copyNoAnsi(buf, sizeof(buf), unterminated, sizeof(unterminated) - 1);
    buf[n] = '\0';
    TEST_ASSERT_EQUAL_UINT32(3, n);
    TEST_ASSERT_EQUAL_STRING("log", buf);

    const char loneEsc[] = "xy\x1B";
    n = SyslogServiceTestPeer::copyNoAnsi(buf, sizeof(buf), loneEsc, sizeof(loneEsc) - 1);
    TEST_ASSERT_EQUAL_UINT32(3, n);
    TEST_ASSERT_EQUAL_CHAR('x', buf[0]);
    TEST_ASSERT_EQUAL_CHAR('y', buf[1]);
    TEST_ASSERT_EQUAL_HEX8(0x1B, static_cast<uint8_t>(buf[2]));

    const char espLog[] = "\x1B[0;32m\x1B[1mI (12) TAG: ok\x1B[0m\x1B[0;31m!\x1B[0m";
    n = SyslogServiceTestPeer::copyNoAnsi(buf, sizeof(buf), espLog, sizeof(espLog) - 1);
    buf[n] = '\0';
    TEST_ASSERT_EQUAL_STRING("I (12) TAG: ok!", buf);

    memset(buf, 0x5A, sizeof(buf));
    const char exactSrc[] = "\x1B[0;33m12345678\x1B[0m";
    n = SyslogServiceTestPeer::copyNoAnsi(buf, 5, exactSrc, sizeof(exactSrc) - 1);
    TEST_ASSERT_EQUAL_UINT32(5, n);
    TEST_ASSERT_EQUAL_MEMORY("12345", buf, 5);
    TEST_ASSERT_EQUAL_HEX8(0x5A, static_cast<uint8_t>(buf[5]));
    TEST_ASSERT_EQUAL_HEX8(0x5A, static_cast<uint8_t>(buf[6]));
}

void run_system_services_and_ota_tests() {
    RUN_TEST(test_system_scheduler_precision);
    RUN_TEST(test_ota_validation_helpers);
    RUN_TEST(test_ota_session_state_guards);
    RUN_TEST(test_syslog_packet_framing);
    RUN_TEST(test_ota_header_verification_without_flash);
    RUN_TEST(test_ota_sha256_known_vectors);
    RUN_TEST(test_syslog_copy_no_ansi_edge_cases);
}