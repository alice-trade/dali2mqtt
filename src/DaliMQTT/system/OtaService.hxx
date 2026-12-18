// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_OTASERVICE_HXX
#define DALIMQTT_OTASERVICE_HXX

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <esp_err.h>
#include <esp_idf_version.h>
#include <esp_ota_ops.h>
#include <etl/string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mutex>
#include <string_view>

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#include <psa/crypto.h>
#else
#include <mbedtls/sha256.h>
#endif

namespace daliMQTT {

enum class OtaStatus : uint8_t { Idle, InProgress, Success, Failed };

struct OtaProgressEvent {
    OtaStatus status{OtaStatus::Idle};
    uint8_t percentage{0};
    const char* stepDescription{""};
};

struct OtaStatusSnapshot {
    OtaStatus status{OtaStatus::Idle};
    uint8_t percentage{0};
    size_t bytesWritten{0};
    size_t totalBytes{0};
    etl::string<64> lastError{};
    etl::string<16> runningPartition{};
    bool pendingVerify{false};
};

using OtaProgressCallback = void (*)(const OtaProgressEvent& event, void* userCtx);
using OtaActivityCallback = void (*)(bool active, void* userCtx);

class OtaService {
  public:
    OtaService();
    ~OtaService();

    OtaService(const OtaService&) = delete;
    OtaService& operator=(const OtaService&) = delete;

    esp_err_t beginSession(size_t expectedSize, std::string_view expectedSha256 = {});
    esp_err_t writeChunk(const uint8_t* data, size_t len);
    esp_err_t finishSession(bool rebootAfterSuccess = true);
    void abortSession(const char* reason = "Update aborted");

    esp_err_t startFromUrl(std::string_view url, std::string_view expectedSha256 = {});

    void scheduleReboot(uint32_t delayMs = 1500);

    [[nodiscard]] inline bool isUpdating() const noexcept;
    [[nodiscard]] inline OtaStatus getStatus() const noexcept;
    [[nodiscard]] OtaStatusSnapshot getSnapshot() const;

    inline void setProgressCallback(OtaProgressCallback cb, void* ctx) noexcept;
    inline void setActivityCallback(OtaActivityCallback cb, void* ctx) noexcept;

    [[nodiscard]] static bool parseHexSha256(std::string_view hex, std::array<uint8_t, 32>& out) noexcept;
    [[nodiscard]] static bool isValidHttpUrl(std::string_view url) noexcept;

  private:
    friend struct OtaServiceTestPeer;

    struct Sha256State {
        Sha256State() = default;
        inline ~Sha256State();

        Sha256State(const Sha256State&) = delete;
        Sha256State& operator=(const Sha256State&) = delete;

        inline bool start() noexcept;
        inline bool update(const uint8_t* data, size_t len) noexcept;
        inline bool finish(std::array<uint8_t, 32>& out) noexcept;
        inline void reset() noexcept;

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
        psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
#else
        mbedtls_sha256_context ctx{};
#endif
        bool active{false};
    };

    static constexpr size_t HEADER_VERIFY_SIZE = 288;
    static constexpr size_t URL_CHUNK_SIZE = 2048;

    esp_err_t beginSessionLocked(size_t expectedSize, std::string_view expectedSha256);
    esp_err_t verifyHeaderLocked() const;
    void failLocked(const char* reason);
    void resetSessionLocked();

    void dispatchProgress(OtaStatus status, uint8_t percentage, const char* desc) const;
    void dispatchActivity(bool active) const;

    static void urlTaskRunner(void* arg);
    void runUrlDownload();
    static void rebootTaskRunner(void* arg);

    mutable std::mutex m_mutex{};
    std::atomic<OtaStatus> m_status{OtaStatus::Idle};
    std::atomic<bool> m_busy{false};
    std::atomic<bool> m_rebootScheduled{false};
    std::atomic<uint32_t> m_rebootDelayMs{1500};

    bool m_sessionActive{false};
    bool m_urlTaskActive{false};
    esp_ota_handle_t m_otaHandle{0};
    const esp_partition_t* m_updatePartition{nullptr};
    size_t m_expectedSize{0};
    size_t m_bytesWritten{0};
    size_t m_lastNotifiedBytes{0};
    uint8_t m_percentage{0};
    uint8_t m_lastNotifiedPct{0};

    std::array<uint8_t, HEADER_VERIFY_SIZE> m_headerBuf{};
    size_t m_headerBufLen{0};
    bool m_headerVerified{false};

    bool m_verifySha256{false};
    std::array<uint8_t, 32> m_expectedSha256{};
    Sha256State m_hasher{};

    etl::string<256> m_targetUrl{};
    etl::string<64> m_urlExpectedSha256{};
    etl::string<64> m_lastError{};
    TaskHandle_t m_urlTaskHandle{nullptr};

    OtaProgressCallback m_progressCb{nullptr};
    void* m_progressCtx{nullptr};
    OtaActivityCallback m_activityCb{nullptr};
    void* m_activityCtx{nullptr};
};

class OtaSessionGuard {
  public:
    inline explicit OtaSessionGuard(OtaService& ota) noexcept;
    inline ~OtaSessionGuard();

    OtaSessionGuard(const OtaSessionGuard&) = delete;
    OtaSessionGuard& operator=(const OtaSessionGuard&) = delete;

    inline void dismiss() noexcept;

  private:
    OtaService& m_ota;
    bool m_active{true};
};

} // namespace daliMQTT

#include "system/OtaService.icc"

#endif // DALIMQTT_OTASERVICE_HXX