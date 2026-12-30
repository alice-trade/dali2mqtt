// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_CONFIGSTRUCTURE_HXX
#define DALIMQTT_CONFIGSTRUCTURE_HXX

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <etl/string.h>
#include <memory>
#include <utility>

namespace daliMQTT {

template <size_t MaxSize> class SharedHeapString {
  public:
    static constexpr size_t MAX_SIZE = MaxSize;

    SharedHeapString() noexcept = default;
    SharedHeapString(const SharedHeapString&) noexcept = default;
    SharedHeapString& operator=(const SharedHeapString&) noexcept = default;
    SharedHeapString(SharedHeapString&& other) noexcept
        : m_data(std::move(other.m_data)), m_len(std::exchange(other.m_len, 0)) {}

    SharedHeapString& operator=(SharedHeapString&& other) noexcept {
        if (this != &other) {
            m_data = std::move(other.m_data);
            m_len = std::exchange(other.m_len, 0);
        }
        return *this;
    }
    ~SharedHeapString() = default;

    SharedHeapString& operator=(const char* src) {
        assign(src);
        return *this;
    }

    void assign(const char* src) {
        if (!src || src[0] == '\0') {
            clear();
            return;
        }
        assign(src, std::strlen(src));
    }

    void assign(const char* src, size_t len) {
        if (!src || len == 0) {
            clear();
            return;
        }
        if (len > MaxSize) {
            len = MaxSize;
        }
        if (m_len == len && m_data && std::memcmp(m_data.get(), src, len) == 0) {
            return;
        }
        auto buf = std::make_shared<char[]>(len + 1);
        std::memcpy(buf.get(), src, len);
        buf[len] = '\0';
        m_data = std::move(buf);
        m_len = len;
    }

    void adopt(std::shared_ptr<const char[]> buf, const size_t len) noexcept {
        if (!buf || len == 0 || len > MaxSize) {
            clear();
            return;
        }
        m_data = std::move(buf);
        m_len = len;
    }

    void clear() noexcept {
        m_data.reset();
        m_len = 0;
    }

    [[nodiscard]] const char* c_str() const noexcept { return m_data ? m_data.get() : ""; }
    [[nodiscard]] size_t length() const noexcept { return m_len; }
    [[nodiscard]] size_t size() const noexcept { return m_len; }
    [[nodiscard]] bool empty() const noexcept { return m_len == 0; }
    [[nodiscard]] static constexpr size_t max_size() noexcept { return MaxSize; }

    [[nodiscard]] bool operator==(const SharedHeapString& rhs) const noexcept {
        if (m_len != rhs.m_len) {
            return false;
        }
        return m_len == 0 || m_data == rhs.m_data || std::memcmp(m_data.get(), rhs.m_data.get(), m_len) == 0;
    }

    [[nodiscard]] bool operator==(const char* rhs) const noexcept {
        if (!rhs) {
            return empty();
        }
        return std::strcmp(c_str(), rhs) == 0;
    }

  private:
    std::shared_ptr<const char[]> m_data{};
    size_t m_len{0};
};

struct BusHardwareConfig {
    bool enabled{false};
    int8_t rxPin{-1};
    int8_t txPin{-1};
    bool invertRx{true};
    bool invertTx{false};
};

struct ConfigStructure {
    etl::string<32> wifiSsid{};
    etl::string<64> wifiPass{};

    etl::string<128> mqttUri{};
    etl::string<32> mqttUser{};
    etl::string<64> mqttPass{};
    etl::string<64> mqttBaseTopic{};
    etl::string<32> clientId{};
    SharedHeapString<2048> mqttCaCert{};

    etl::string<32> httpDomain{};
    etl::string<32> httpUser{};
    etl::string<64> httpPass{};

    std::array<BusHardwareConfig, 1> buses{};

    etl::string<64> syslogServer{};
    bool syslogEnabled{false};

    uint32_t telemetryIntervalSec{};
    uint32_t daliPollIntervalMs{300000};

    bool hassDiscoveryEnabled{false};
    etl::string<32> hassDiscoveryPrefix{};
    bool rawMonitorEnabled{false};

    bool configuredFlag{false};

    [[nodiscard]] bool isMqttConfigured() const noexcept { return !mqttUri.empty(); }

    [[nodiscard]] bool isFullyConfigured() const noexcept { return configuredFlag && isMqttConfigured(); }
};

} // namespace daliMQTT

#endif // DALIMQTT_CONFIGSTRUCTURE_HXX