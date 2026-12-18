// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "system/SyslogService.hxx"
#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <esp_timer.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>

namespace daliMQTT {

static constexpr char TAG[] = "SyslogService";
static std::atomic<SyslogService*> g_syslogServiceInstance{nullptr};
static std::atomic<vprintf_like_t> g_originalVprintf{nullptr};

namespace {

struct StaticDnsResolver {
    std::atomic<bool> busy{false};
    std::atomic<uint32_t> generation{0};
    std::atomic<bool> resolved{false};
    std::atomic<uint32_t> addrV4{0};
    char hostname[65]{};
};
StaticDnsResolver g_dnsResolver;

struct ActiveHookGuard {
    std::atomic<uint32_t>& count;
    explicit ActiveHookGuard(std::atomic<uint32_t>& c) noexcept : count(c) {
        count.fetch_add(1, std::memory_order_seq_cst);
    }
    ~ActiveHookGuard() { count.fetch_sub(1, std::memory_order_seq_cst); }
};

} // namespace

size_t SyslogService::copyNoAnsi(char* dst, const size_t dstCap, const char* src, const size_t srcLen) noexcept {
    size_t out = 0;
    for (size_t i = 0; i < srcLen && out < dstCap; ++i) {
        if (src[i] == '\x1B' && (i + 1) < srcLen && src[i + 1] == '[') {
            i += 2;
            while (i < srcLen &&
                   (static_cast<unsigned char>(src[i]) < 0x40 || static_cast<unsigned char>(src[i]) > 0x7E)) {
                ++i;
            }
            continue;
        }
        dst[out++] = src[i];
    }
    return out;
}

SyslogService::SyslogService() = default;

SyslogService::~SyslogService() {
    stop();
}

esp_err_t SyslogService::start(const char* serverAddr) {
    if (!serverAddr || strlen(serverAddr) == 0 || strlen(serverAddr) > m_serverAddr.max_size())
        return ESP_ERR_INVALID_ARG;

    if (m_running.load()) {
        stop();
    }

    m_serverAddr = serverAddr;
    m_sockFd = -1;
    m_lastConnectAttemptUs = -RECONNECT_INTERVAL_US;
    m_lastDnsAttemptUs = -RECONNECT_INTERVAL_US;
    m_dnsGen = 0;
    m_dnsPending = false;

    if (!m_taskDoneSem) {
        m_taskDoneSem = xSemaphoreCreateBinaryStatic(&m_taskDoneSemBuf);
    }
    xSemaphoreTake(m_taskDoneSem, 0);

    m_ringBuf = xRingbufferCreate(RING_BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    if (!m_ringBuf)
        return ESP_ERR_NO_MEM;

    m_running.store(true, std::memory_order_release);
    TaskHandle_t createdTask = nullptr;

    const BaseType_t res = xTaskCreate(syslogTaskRunner, "syslog_task", 4096, this, 4, &createdTask);
    if (res != pdPASS) {
        m_running.store(false, std::memory_order_release);
        vRingbufferDelete(m_ringBuf);
        m_ringBuf = nullptr;
        return ESP_FAIL;
    }
    m_taskHandle.store(createdTask, std::memory_order_release);

    if (g_originalVprintf.load(std::memory_order_acquire) == nullptr) {
        g_originalVprintf.store(&vprintf, std::memory_order_release);
    }
    g_syslogServiceInstance.store(this, std::memory_order_release);
    if (const auto prev = esp_log_set_vprintf(&syslogVprintfHook); prev && prev != &syslogVprintfHook) {
        g_originalVprintf.store(prev, std::memory_order_release);
    }

    ESP_LOGI(TAG, "Remote Syslog logging initialized -> %s:514", m_serverAddr.c_str());
    return ESP_OK;
}

void SyslogService::stop() {
    if (!m_running.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (const auto orig = g_originalVprintf.exchange(nullptr, std::memory_order_acq_rel)) {
        esp_log_set_vprintf(orig);
    }
    g_syslogServiceInstance.store(nullptr, std::memory_order_release);

    vTaskDelay(pdMS_TO_TICKS(10));
    while (m_activeHookCalls.load(std::memory_order_seq_cst) > 0) {
        vTaskDelay(pdMS_TO_TICKS(2));
    }

    if (m_taskHandle.load(std::memory_order_acquire) != nullptr) {
        if (m_ringBuf) {
            constexpr char dummy = '\0';
            xRingbufferSend(m_ringBuf, &dummy, 1, 0);
        }
        if (m_taskDoneSem) {
            xSemaphoreTake(m_taskDoneSem, portMAX_DELAY);
        }
        m_taskHandle.store(nullptr, std::memory_order_release);
    }

    if (m_ringBuf) {
        vRingbufferDelete(m_ringBuf);
        m_ringBuf = nullptr;
    }
    m_dnsPending = false;

    std::lock_guard<std::mutex> lock(m_socketMutex);
    if (m_sockFd >= 0) {
        close(m_sockFd);
        m_sockFd = -1;
    }
}

void SyslogService::enqueueFormattedLog(SyslogService* inst, const char* format, va_list args) {
    char msgBuf[MAX_LOG_PAYLOAD];
    const int len = vsnprintf(msgBuf, sizeof(msgBuf), format, args);
    if (len > 0) {
        const size_t actualLen =
            (static_cast<size_t>(len) < sizeof(msgBuf)) ? static_cast<size_t>(len) : (sizeof(msgBuf) - 1);
        xRingbufferSend(inst->m_ringBuf, msgBuf, actualLen, 0);
    }
}

int SyslogService::syslogVprintfHook(const char* format, va_list args) {
    int ret = 0;
    if (const auto orig = g_originalVprintf.load(std::memory_order_acquire)) {
        va_list cpy;
        va_copy(cpy, args);
        ret = orig(format, cpy);
        va_end(cpy);
    }

    if (xPortInIsrContext())
        return ret;

    auto* inst = g_syslogServiceInstance.load(std::memory_order_acquire);
    if (!inst)
        return ret;

    ActiveHookGuard guard(inst->m_activeHookCalls);
    if (!inst->m_running.load(std::memory_order_acquire) || !inst->m_ringBuf)
        return ret;

    if (xTaskGetCurrentTaskHandle() == inst->m_taskHandle.load(std::memory_order_acquire))
        return ret;

    enqueueFormattedLog(inst, format, args);
    return ret;
}

void SyslogService::syslogTaskRunner(void* arg) {
    auto* self = static_cast<SyslogService*>(arg);
    self->syslogWorkerLoop();
    if (self->m_taskDoneSem) {
        xSemaphoreGive(self->m_taskDoneSem);
    }
    vTaskDelete(nullptr);
}

void SyslogService::dnsTaskRunner(void*) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;

    if (getaddrinfo(g_dnsResolver.hostname, "514", &hints, &res) == 0 && res != nullptr) {
        if (res->ai_family == AF_INET && res->ai_addrlen >= sizeof(sockaddr_in)) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
            g_dnsResolver.addrV4.store(sin->sin_addr.s_addr, std::memory_order_release);
            g_dnsResolver.resolved.store(true, std::memory_order_release);
        }
        freeaddrinfo(res);
    }

    g_dnsResolver.busy.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

bool SyslogService::ensureSocketConnected() {
    {
        std::lock_guard<std::mutex> lock(m_socketMutex);
        if (m_sockFd >= 0) {
            return true;
        }
    }

    uint32_t targetIpV4 = 0;
    in_addr parsedAddr{};
    if (inet_pton(AF_INET, m_serverAddr.c_str(), &parsedAddr) == 1) {
        targetIpV4 = parsedAddr.s_addr;
    } else {
        bool haveIp = false;
        if (m_dnsPending) {
            if (g_dnsResolver.busy.load(std::memory_order_acquire)) {
                return false;
            }
            m_dnsPending = false;
            if (g_dnsResolver.generation.load(std::memory_order_relaxed) == m_dnsGen &&
                g_dnsResolver.resolved.load(std::memory_order_acquire)) {
                targetIpV4 = g_dnsResolver.addrV4.load(std::memory_order_acquire);
                haveIp = true;
            } else {
                m_lastDnsAttemptUs = esp_timer_get_time();
                return false;
            }
        }

        if (!haveIp) {
            const int64_t nowDns = esp_timer_get_time();
            if (nowDns - m_lastDnsAttemptUs >= RECONNECT_INTERVAL_US &&
                !g_dnsResolver.busy.exchange(true, std::memory_order_acq_rel)) {
                m_lastDnsAttemptUs = nowDns;
                snprintf(g_dnsResolver.hostname, sizeof(g_dnsResolver.hostname), "%s", m_serverAddr.c_str());
                g_dnsResolver.resolved.store(false, std::memory_order_relaxed);
                g_dnsResolver.addrV4.store(0, std::memory_order_relaxed);
                m_dnsGen = g_dnsResolver.generation.fetch_add(1, std::memory_order_relaxed) + 1;
                m_dnsPending = true;

                if (xTaskCreate(dnsTaskRunner, "syslog_dns", 3584, nullptr, 3, nullptr) != pdPASS) {
                    m_dnsPending = false;
                    g_dnsResolver.busy.store(false, std::memory_order_release);
                }
            }
            return false;
        }
    }

    const int64_t now = esp_timer_get_time();
    if (now - m_lastConnectAttemptUs < RECONNECT_INTERVAL_US) {
        return false;
    }
    m_lastConnectAttemptUs = now;

    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(514);
    dest.sin_addr.s_addr = targetIpV4;

    int newFd = socket(AF_INET, SOCK_DGRAM, 0);
    if (newFd >= 0) {
        constexpr timeval tv{.tv_sec = 0, .tv_usec = 100'000};
        setsockopt(newFd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        if (connect(newFd, reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)) != 0) {
            close(newFd);
            newFd = -1;
        }
    }

    std::lock_guard<std::mutex> lock(m_socketMutex);
    m_sockFd = newFd;
    return m_sockFd >= 0;
}

void SyslogService::syslogWorkerLoop() {
    size_t itemSize = 0;

    while (m_running.load(std::memory_order_relaxed)) {
        const auto item = static_cast<char*>(xRingbufferReceive(m_ringBuf, &itemSize, pdMS_TO_TICKS(100)));
        if (!item) {
            continue;
        }

        if (itemSize > 0 && item[0] != '\0') {
            if (ensureSocketConnected()) {
                sendUdpPacket(item, itemSize);
            }
        }
        vRingbufferReturnItem(m_ringBuf, item);
    }
}

void SyslogService::sendUdpPacket(const char* msg, size_t len) {
    std::lock_guard<std::mutex> lock(m_socketMutex);
    if (m_sockFd < 0 || len == 0)
        return;

    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) {
        len--;
    }
    if (len == 0)
        return;

    char cleanMsg[MAX_LOG_PAYLOAD];
    const size_t cleanLen = copyNoAnsi(cleanMsg, sizeof(cleanMsg), msg, len);
    if (cleanLen == 0)
        return;

    unsigned pri = 14;
    switch (cleanMsg[0]) {
    case 'E':
        pri = 11;
        break;
    case 'W':
        pri = 12;
        break;
    case 'I':
        pri = 14;
        break;
    case 'D':
    case 'V':
        pri = 15;
        break;
    default:
        break;
    }

    char packetBuf[MAX_LOG_PAYLOAD + 48];
    const int headerLen = snprintf(packetBuf, sizeof(packetBuf), "<%u>1 - - dalimqtt - - - ", pri);
    if (headerLen <= 0 || static_cast<size_t>(headerLen) >= sizeof(packetBuf))
        return;

    const size_t maxPayload = sizeof(packetBuf) - static_cast<size_t>(headerLen);
    const size_t copyLen = (cleanLen < maxPayload) ? cleanLen : maxPayload;

    memcpy(packetBuf + headerLen, cleanMsg, copyLen);

    if (send(m_sockFd, packetBuf, static_cast<size_t>(headerLen) + copyLen, 0) < 0) {
        close(m_sockFd);
        m_sockFd = -1;
    }
}

} // namespace daliMQTT