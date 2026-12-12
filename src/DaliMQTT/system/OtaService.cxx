// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "system/OtaService.hxx"
#include <algorithm>
#include <array>
#include <cstring>
#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_system.h>

namespace daliMQTT {

static constexpr char TAG[] = "OtaService";

static_assert(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t) == 288,
              "Unexpected ESP-IDF image header + app_desc layout");

namespace {

constexpr int hexNibble(const char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

struct HttpClientGuard {
    esp_http_client_handle_t handle{nullptr};
    explicit HttpClientGuard(esp_http_client_handle_t h) noexcept : handle(h) {}
    ~HttpClientGuard() {
        if (handle) {
            esp_http_client_close(handle);
            esp_http_client_cleanup(handle);
        }
    }
    HttpClientGuard(const HttpClientGuard&) = delete;
    HttpClientGuard& operator=(const HttpClientGuard&) = delete;
};

template <size_t N> void copyTruncated(etl::string<N>& dst, const char* src) noexcept {
    dst.clear();
    if (!src) {
        return;
    }
    const size_t len = std::min(strlen(src), dst.max_size());
    dst.assign(src, len);
}

} // namespace

OtaService::OtaService() = default;

OtaService::~OtaService() {
    TaskHandle_t taskToDelete = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        taskToDelete = m_urlTaskHandle;
        m_urlTaskHandle = nullptr;
        if (m_sessionActive) {
            resetSessionLocked();
        }
        m_urlTaskActive = false;
        m_busy.store(false, std::memory_order_release);
    }
    if (taskToDelete) {
        vTaskDelete(taskToDelete);
    }
}

bool OtaService::parseHexSha256(const std::string_view hex, std::array<uint8_t, 32>& out) noexcept {
    if (hex.size() != 64) {
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        const int hi = hexNibble(hex[i * 2]);
        const int lo = hexNibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool OtaService::isValidHttpUrl(const std::string_view url) noexcept {
    if (url.empty() || url.size() > 256) {
        return false;
    }
    if (!((url.starts_with("http://") && url.size() > 7) || (url.starts_with("https://") && url.size() > 8))) {
        return false;
    }
    return std::ranges::all_of(url, [](const char ch) noexcept {
        const auto uc = static_cast<unsigned char>(ch);
        return uc > 0x20 && uc < 0x7F;
    });
}

void OtaService::dispatchProgress(const OtaStatus status, const uint8_t percentage, const char* desc) const {
    OtaProgressCallback cb = nullptr;
    void* ctx = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cb = m_progressCb;
        ctx = m_progressCtx;
    }
    if (cb) {
        const OtaProgressEvent ev{.status = status, .percentage = percentage, .stepDescription = desc ? desc : ""};
        cb(ev, ctx);
    }
}

void OtaService::dispatchActivity(const bool active) const {
    OtaActivityCallback cb = nullptr;
    void* ctx = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cb = m_activityCb;
        ctx = m_activityCtx;
    }
    if (cb) {
        cb(active, ctx);
    }
}

void OtaService::resetSessionLocked() {
    if (m_otaHandle != 0) {
        esp_ota_abort(m_otaHandle);
        m_otaHandle = 0;
    }
    m_hasher.reset();
    m_sessionActive = false;
    m_updatePartition = nullptr;
    m_expectedSize = 0;
    m_bytesWritten = 0;
    m_lastNotifiedBytes = 0;
    m_headerBufLen = 0;
    m_headerVerified = false;
    m_verifySha256 = false;
    m_lastNotifiedPct = 0;
}

void OtaService::failLocked(const char* reason) {
    resetSessionLocked();
    copyTruncated(m_lastError, reason);
    m_percentage = 0;
    m_status.store(OtaStatus::Failed, std::memory_order_release);
    if (!m_urlTaskActive) {
        m_busy.store(false, std::memory_order_release);
    }
}

esp_err_t OtaService::beginSessionLocked(const size_t expectedSize, const std::string_view expectedSha256) {
    if (expectedSize > 0 && expectedSize < HEADER_VERIFY_SIZE) {
        copyTruncated(m_lastError, "Firmware image is too small");
        return ESP_ERR_INVALID_ARG;
    }

    const esp_partition_t* nextPart = esp_ota_get_next_update_partition(nullptr);
    if (!nextPart) {
        copyTruncated(m_lastError, "No OTA partition available");
        return ESP_ERR_NOT_FOUND;
    }

    if (expectedSize > 0 && expectedSize > nextPart->size) {
        ESP_LOGE(TAG, "Firmware size (%zu) exceeds partition '%s' capacity (%lu)", expectedSize, nextPart->label,
                 static_cast<unsigned long>(nextPart->size));
        copyTruncated(m_lastError, "Firmware exceeds OTA partition size");
        return ESP_ERR_INVALID_SIZE;
    }

    m_verifySha256 = false;
    if (!expectedSha256.empty()) {
        if (!parseHexSha256(expectedSha256, m_expectedSha256)) {
            copyTruncated(m_lastError, "Invalid SHA-256 format");
            return ESP_ERR_INVALID_ARG;
        }
        if (!m_hasher.start()) {
            copyTruncated(m_lastError, "Failed to initialize SHA-256");
            return ESP_ERR_NO_MEM;
        }
        m_verifySha256 = true;
    }

    const esp_err_t err = esp_ota_begin(nextPart, OTA_WITH_SEQUENTIAL_WRITES, &m_otaHandle);
    if (err != ESP_OK) {
        m_hasher.reset();
        m_verifySha256 = false;
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        copyTruncated(m_lastError, "Failed to start OTA write");
        return err;
    }

    m_sessionActive = true;
    m_updatePartition = nextPart;
    m_expectedSize = expectedSize;
    m_bytesWritten = 0;
    m_lastNotifiedBytes = 0;
    m_percentage = 0;
    m_lastNotifiedPct = 0;
    m_headerBufLen = 0;
    m_headerVerified = false;
    m_lastError.clear();
    m_status.store(OtaStatus::InProgress, std::memory_order_release);
    m_busy.store(true, std::memory_order_release);

    ESP_LOGI(TAG, "OTA session started on partition '%s' (expected=%zu bytes, sha256=%s)", nextPart->label,
             expectedSize, m_verifySha256 ? "yes" : "no");
    return ESP_OK;
}

esp_err_t OtaService::beginSession(const size_t expectedSize, const std::string_view expectedSha256) {
    esp_err_t err = ESP_OK;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_sessionActive || m_urlTaskActive || m_busy.load(std::memory_order_acquire) ||
            m_rebootScheduled.load(std::memory_order_acquire)) {
            ESP_LOGW(TAG, "OTA update already in progress");
            return ESP_ERR_INVALID_STATE;
        }
        err = beginSessionLocked(expectedSize, expectedSha256);
    }
    if (err == ESP_OK) {
        dispatchActivity(true);
        dispatchProgress(OtaStatus::InProgress, 0, "Flashing firmware...");
    }
    return err;
}

esp_err_t OtaService::verifyHeaderLocked() const {
    esp_image_header_t imgHdr{};
    memcpy(&imgHdr, m_headerBuf.data(), sizeof(imgHdr));
    if (imgHdr.magic != ESP_IMAGE_HEADER_MAGIC) {
        ESP_LOGE(TAG, "Invalid image magic: 0x%02X", imgHdr.magic);
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }
#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
    if (static_cast<uint16_t>(imgHdr.chip_id) != CONFIG_IDF_FIRMWARE_CHIP_ID) {
        ESP_LOGE(TAG, "Chip ID mismatch: incoming=0x%04X, expected=0x%04X", static_cast<unsigned>(imgHdr.chip_id),
                 static_cast<unsigned>(CONFIG_IDF_FIRMWARE_CHIP_ID));
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }
#endif

    esp_app_desc_t incomingDesc{};
    constexpr size_t appDescOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
    memcpy(&incomingDesc, m_headerBuf.data() + appDescOffset, sizeof(incomingDesc));

    if (incomingDesc.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        ESP_LOGE(TAG, "Invalid esp_app_desc magic: 0x%08lX", static_cast<unsigned long>(incomingDesc.magic_word));
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }

    const esp_app_desc_t* runningDesc = esp_app_get_description();
    if (runningDesc &&
        strncmp(incomingDesc.project_name, runningDesc->project_name, sizeof(incomingDesc.project_name)) != 0) {
        ESP_LOGE(TAG, "Project mismatch: incoming='%.32s', running='%.32s'", incomingDesc.project_name,
                 runningDesc->project_name);
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }

    ESP_LOGI(TAG, "Verified incoming image: project='%.32s', version='%.32s'", incomingDesc.project_name,
             incomingDesc.version);
    return ESP_OK;
}

esp_err_t OtaService::writeChunk(const uint8_t* data, const size_t len) {
    if (len == 0) {
        return ESP_OK;
    }
    if (!data) {
        return ESP_ERR_INVALID_ARG;
    }

    bool shouldNotifyProgress = false;
    uint8_t notifyPct = 0;
    const char* failReason = nullptr;
    esp_err_t err = ESP_OK;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_sessionActive || !m_updatePartition) {
            return ESP_ERR_INVALID_STATE;
        }

        if (len > m_updatePartition->size - m_bytesWritten ||
            (m_expectedSize > 0 && len > m_expectedSize - m_bytesWritten)) {
            failReason = "Firmware data exceeds expected size";
            failLocked(failReason);
            err = ESP_ERR_INVALID_SIZE;
        } else {
            if (!m_headerVerified) {
                const size_t need = HEADER_VERIFY_SIZE - m_headerBufLen;
                const size_t toCopy = std::min(need, len);
                memcpy(m_headerBuf.data() + m_headerBufLen, data, toCopy);
                m_headerBufLen += toCopy;

                if (m_headerBuf[0] != ESP_IMAGE_HEADER_MAGIC) {
                    failReason = "Invalid firmware image header";
                    failLocked(failReason);
                    err = ESP_ERR_OTA_VALIDATE_FAILED;
                } else if (m_headerBufLen == HEADER_VERIFY_SIZE) {
                    err = verifyHeaderLocked();
                    if (err != ESP_OK) {
                        failReason = "Incompatible or corrupted firmware image";
                        failLocked(failReason);
                    } else {
                        m_headerVerified = true;
                    }
                }
            }

            if (err == ESP_OK && m_verifySha256 && !m_hasher.update(data, len)) {
                failReason = "SHA-256 computation error";
                failLocked(failReason);
                err = ESP_FAIL;
            }

            if (err == ESP_OK) {
                err = esp_ota_write(m_otaHandle, data, len);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
                    failReason = "Flash write error";
                    failLocked(failReason);
                } else {
                    m_bytesWritten += len;
                    if (m_expectedSize > 0) {
                        const uint8_t pct = static_cast<uint8_t>(std::clamp<uint64_t>(
                            (static_cast<uint64_t>(m_bytesWritten) * 100ULL) / m_expectedSize, 0, 100));
                        m_percentage = pct;
                        if (pct >= m_lastNotifiedPct + 5 || (pct == 100 && m_lastNotifiedPct != 100)) {
                            m_lastNotifiedPct = pct;
                            notifyPct = pct;
                            shouldNotifyProgress = true;
                        }
                    } else if (m_bytesWritten - m_lastNotifiedBytes >= 131072) {
                        m_lastNotifiedBytes = m_bytesWritten;
                        notifyPct = 0;
                        shouldNotifyProgress = true;
                    }
                }
            }
        }
    }

    if (failReason) {
        dispatchActivity(false);
        dispatchProgress(OtaStatus::Failed, 0, failReason);
    } else if (shouldNotifyProgress) {
        dispatchProgress(OtaStatus::InProgress, notifyPct, "Flashing firmware...");
    }
    return err;
}

esp_err_t OtaService::finishSession(const bool rebootAfterSuccess) {
    const char* failReason = nullptr;
    esp_err_t err = ESP_OK;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_sessionActive || !m_updatePartition) {
            return ESP_ERR_INVALID_STATE;
        }

        if (!m_headerVerified || m_bytesWritten < HEADER_VERIFY_SIZE) {
            failReason = "Incomplete firmware image";
            failLocked(failReason);
            err = ESP_ERR_INVALID_SIZE;
        } else if (m_expectedSize > 0 && m_bytesWritten != m_expectedSize) {
            ESP_LOGE(TAG, "Size mismatch: written=%zu, expected=%zu", m_bytesWritten, m_expectedSize);
            failReason = "Firmware size mismatch";
            failLocked(failReason);
            err = ESP_ERR_INVALID_SIZE;
        } else if (m_verifySha256) {
            std::array<uint8_t, 32> actualHash{};
            if (!m_hasher.finish(actualHash) || actualHash != m_expectedSha256) {
                ESP_LOGE(TAG, "Firmware SHA-256 verification failed");
                failReason = "SHA-256 checksum mismatch";
                failLocked(failReason);
                err = ESP_ERR_INVALID_CRC;
            }
        }

        if (err == ESP_OK) {
            const esp_ota_handle_t handle = m_otaHandle;
            m_otaHandle = 0;
            err = esp_ota_end(handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
                failReason = "Firmware image validation failed";
                failLocked(failReason);
            }
        }

        if (err == ESP_OK) {
            err = esp_ota_set_boot_partition(m_updatePartition);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
                failReason = "Failed to activate new partition";
                failLocked(failReason);
            } else {
                ESP_LOGI(TAG, "OTA finalized on '%s' (%zu bytes). Ready to reboot.", m_updatePartition->label,
                         m_bytesWritten);
                resetSessionLocked();
                m_lastError.clear();
                m_percentage = 100;
                m_status.store(OtaStatus::Success, std::memory_order_release);
            }
        }
    }

    if (failReason) {
        dispatchActivity(false);
        dispatchProgress(OtaStatus::Failed, 0, failReason);
        return err;
    }

    dispatchProgress(OtaStatus::Success, 100, "Update successful. Rebooting...");
    if (rebootAfterSuccess) {
        scheduleReboot(1500);
    }
    return ESP_OK;
}

void OtaService::abortSession(const char* reason) {
    bool wasActive = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_sessionActive) {
            wasActive = true;
            failLocked(reason ? reason : "Update aborted");
        }
    }
    if (wasActive) {
        ESP_LOGW(TAG, "OTA session aborted: %s", reason ? reason : "Update aborted");
        dispatchActivity(false);
        dispatchProgress(OtaStatus::Failed, 0, reason ? reason : "Update aborted");
    }
}

esp_err_t OtaService::startFromUrl(const std::string_view url, const std::string_view expectedSha256) {
    if (!isValidHttpUrl(url)) {
        ESP_LOGE(TAG, "Invalid OTA URL");
        return ESP_ERR_INVALID_ARG;
    }

    if (!expectedSha256.empty()) {
        std::array<uint8_t, 32> dummy{};
        if (!parseHexSha256(expectedSha256, dummy)) {
            ESP_LOGE(TAG, "Invalid OTA SHA-256 format");
            return ESP_ERR_INVALID_ARG;
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_sessionActive || m_urlTaskActive || m_busy.load(std::memory_order_acquire) ||
            m_rebootScheduled.load(std::memory_order_acquire)) {
            ESP_LOGW(TAG, "OTA update already in progress");
            return ESP_ERR_INVALID_STATE;
        }
        m_targetUrl.assign(url.data(), url.size());
        m_urlExpectedSha256.assign(expectedSha256.data(), expectedSha256.size());
        m_lastError.clear();
        m_percentage = 0;
        m_urlTaskActive = true;
        m_status.store(OtaStatus::InProgress, std::memory_order_release);
        m_busy.store(true, std::memory_order_release);

        if (xTaskCreate(urlTaskRunner, "ota_url_worker", 12288, this, 4, &m_urlTaskHandle) != pdPASS) {
            m_urlTaskActive = false;
            m_urlTaskHandle = nullptr;
            copyTruncated(m_lastError, "Failed to create OTA task");
            m_status.store(OtaStatus::Failed, std::memory_order_release);
            m_busy.store(false, std::memory_order_release);
            return ESP_ERR_NO_MEM;
        }
    }

    return ESP_OK;
}

void OtaService::urlTaskRunner(void* arg) {
    auto* self = static_cast<OtaService*>(arg);
    self->runUrlDownload();
    {
        std::lock_guard<std::mutex> lock(self->m_mutex);
        self->m_urlTaskHandle = nullptr;
        self->m_urlTaskActive = false;
        if (!self->m_sessionActive && !self->m_rebootScheduled.load(std::memory_order_acquire)) {
            self->m_busy.store(false, std::memory_order_release);
        }
    }
    vTaskDelete(nullptr);
}

void OtaService::runUrlDownload() {
    etl::string<256> urlCopy;
    etl::string<64> shaCopy;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        urlCopy = m_targetUrl;
        shaCopy = m_urlExpectedSha256;
    }

    auto failPreSession = [this](const char* reason) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            copyTruncated(m_lastError, reason);
            m_percentage = 0;
            m_status.store(OtaStatus::Failed, std::memory_order_release);
        }
        ESP_LOGE(TAG, "URL OTA failed: %s", reason);
        dispatchProgress(OtaStatus::Failed, 0, reason);
    };

    ESP_LOGI(TAG, "Starting URL OTA from: %s", urlCopy.c_str());
    dispatchProgress(OtaStatus::InProgress, 0, "Connecting to firmware URL...");

    std::array<uint8_t, URL_CHUNK_SIZE> readBuf{};

    esp_http_client_config_t httpCfg{};
    httpCfg.url = urlCopy.c_str();
    httpCfg.timeout_ms = 15000;
    httpCfg.buffer_size = static_cast<int>(URL_CHUNK_SIZE);
    httpCfg.buffer_size_tx = 2048;
    httpCfg.keep_alive_enable = true;
    httpCfg.max_redirection_count = 5;
    httpCfg.crt_bundle_attach = esp_crt_bundle_attach;

    HttpClientGuard clientGuard{esp_http_client_init(&httpCfg)};
    if (!clientGuard.handle) {
        failPreSession("Failed to initialize HTTP client");
        return;
    }

    esp_http_client_set_header(clientGuard.handle, "User-Agent", "ESP32-DaliBridge");

    esp_err_t openErr = ESP_FAIL;
    int statusCode = 0;
    int64_t contentLen = -1;
    bool isChunked = false;
    const bool startedHttps = urlCopy.starts_with("https://");

    for (int redirect = 0; redirect <= 5; ++redirect) {
        openErr = esp_http_client_open(clientGuard.handle, 0);
        if (openErr != ESP_OK) {
            break;
        }
        contentLen = esp_http_client_fetch_headers(clientGuard.handle);
        if (contentLen < 0) {
            openErr = ESP_FAIL;
            break;
        }
        statusCode = esp_http_client_get_status_code(clientGuard.handle);
        isChunked = esp_http_client_is_chunked_response(clientGuard.handle);

        if (statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308) {
            if (redirect == 5) {
                openErr = ESP_ERR_HTTP_MAX_REDIRECT;
                break;
            }
            openErr = esp_http_client_set_redirection(clientGuard.handle);
            esp_http_client_close(clientGuard.handle);
            if (openErr != ESP_OK) {
                break;
            }
            if (startedHttps && esp_http_client_get_transport_type(clientGuard.handle) != HTTP_TRANSPORT_OVER_SSL) {
                ESP_LOGE(TAG, "Blocked HTTPS to HTTP redirect downgrade");
                openErr = ESP_ERR_INVALID_STATE;
                break;
            }
            continue;
        }
        break;
    }

    if (openErr != ESP_OK) {
        ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(openErr));
        failPreSession("Failed to connect to firmware server");
        return;
    }

    if (statusCode != 200 || (contentLen == 0 && !isChunked)) {
        ESP_LOGE(TAG, "Unexpected HTTP response (status=%d, len=%lld, chunked=%d)", statusCode,
                 static_cast<long long>(contentLen), isChunked ? 1 : 0);
        failPreSession("HTTP server returned invalid response");
        return;
    }

    const size_t expectedSize = (!isChunked && contentLen > 0) ? static_cast<size_t>(contentLen) : 0;
    esp_err_t beginErr = ESP_OK;
    etl::string<64> beginErrMsg;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        beginErr = beginSessionLocked(expectedSize, std::string_view(shaCopy.data(), shaCopy.size()));
        if (beginErr != ESP_OK) {
            m_percentage = 0;
            m_status.store(OtaStatus::Failed, std::memory_order_release);
            beginErrMsg = m_lastError;
        }
    }
    if (beginErr != ESP_OK) {
        dispatchProgress(OtaStatus::Failed, 0, beginErrMsg.empty() ? "Failed to start OTA" : beginErrMsg.c_str());
        return;
    }

    dispatchActivity(true);
    dispatchProgress(OtaStatus::InProgress, 0, "Downloading and flashing firmware...");

    OtaSessionGuard sessionGuard(*this);
    int eagainRetries = 0;

    while (true) {
        const int readLen = esp_http_client_read(clientGuard.handle, reinterpret_cast<char*>(readBuf.data()),
                                                 static_cast<int>(URL_CHUNK_SIZE));
        if (readLen == -ESP_ERR_HTTP_EAGAIN) {
            if (++eagainRetries <= 5) {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
            abortSession("HTTP download timed out");
            sessionGuard.dismiss();
            return;
        }
        eagainRetries = 0;

        if (readLen < 0) {
            abortSession("HTTP download read error");
            sessionGuard.dismiss();
            return;
        }
        if (readLen == 0) {
            if (!esp_http_client_is_complete_data_received(clientGuard.handle)) {
                abortSession("HTTP connection closed prematurely");
                sessionGuard.dismiss();
                return;
            }
            break;
        }

        if (writeChunk(readBuf.data(), static_cast<size_t>(readLen)) != ESP_OK) {
            sessionGuard.dismiss();
            return;
        }
        vTaskDelay(1);
    }

    sessionGuard.dismiss();
    finishSession(true);
}

void OtaService::rebootTaskRunner(void* arg) {
    auto* self = static_cast<OtaService*>(arg);
    const uint32_t delayMs = self->m_rebootDelayMs.exchange(0, std::memory_order_acquire);
    vTaskDelay(pdMS_TO_TICKS(delayMs));
    esp_restart();
}

void OtaService::scheduleReboot(const uint32_t delayMs) {
    if (m_rebootScheduled.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    m_rebootDelayMs.store(delayMs, std::memory_order_release);
    const BaseType_t res = xTaskCreate(rebootTaskRunner, "ota_reboot", 3072, this, 5, nullptr);
    if (res != pdPASS) {
        vTaskDelay(pdMS_TO_TICKS(delayMs));
        esp_restart();
    }
}

OtaStatusSnapshot OtaService::getSnapshot() const {
    OtaStatusSnapshot snap{};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snap.status = m_status.load(std::memory_order_acquire);
        snap.percentage = m_percentage;
        snap.bytesWritten = m_bytesWritten;
        snap.totalBytes = m_expectedSize;
        snap.lastError = m_lastError;
    }

    if (const esp_partition_t* running = esp_ota_get_running_partition()) {
        copyTruncated(snap.runningPartition, running->label);
        esp_ota_img_states_t state{};
        if (esp_ota_get_state_partition(running, &state) == ESP_OK) {
            snap.pendingVerify = (state == ESP_OTA_IMG_PENDING_VERIFY);
        }
    }
    return snap;
}

} // namespace daliMQTT