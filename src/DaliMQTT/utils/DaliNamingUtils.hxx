// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_DALINAMINGUTILS_HXX
#define DALIMQTT_DALINAMINGUTILS_HXX

#include "utils/NvsHandle.hxx"
#include <ArduinoJson.h>
#include <cstdio>
#include <memory>
#include <new>

namespace daliMQTT::utils {

inline constexpr size_t MAX_NAMES_JSON_SIZE = 3072;

__attribute__((noinline)) inline bool loadDeviceNames(JsonDocument& outDoc, const JsonDocument* filter = nullptr) {
    const NvsHandle nvs(NVS_NAMES_NAMESPACE, NVS_READONLY);
    if (!nvs)
        return false;

    size_t reqSize = 0;
    if (nvs_get_str(nvs.get(), "names_json", nullptr, &reqSize) != ESP_OK || reqSize <= 2 ||
        reqSize > MAX_NAMES_JSON_SIZE) {
        return false;
    }

    std::unique_ptr<char[]> buf(new (std::nothrow) char[reqSize]);
    if (!buf)
        return false;

    if (nvs_get_str(nvs.get(), "names_json", buf.get(), &reqSize) != ESP_OK || reqSize <= 2)
        return false;

    const char* raw = buf.get();
    const auto err = filter ? deserializeJson(outDoc, raw, reqSize - 1, DeserializationOption::Filter(*filter))
                            : deserializeJson(outDoc, raw, reqSize - 1);
    return err == DeserializationError::Ok && outDoc.is<JsonObject>();
}

inline bool getDeviceCustomName(const char* longAddrStr, char* outName, const size_t outNameSize) {
    if (!outName || outNameSize == 0)
        return false;

    outName[0] = '\0';
    if (!longAddrStr || longAddrStr[0] == '\0')
        return false;

    JsonDocument filter;
    filter[longAddrStr] = true;

    JsonDocument doc;
    if (loadDeviceNames(doc, &filter)) {
        if (doc[longAddrStr].is<const char*>()) {
            const char* name = doc[longAddrStr].as<const char*>();
            if (name && name[0] != '\0') {
                snprintf(outName, outNameSize, "%s", name);
                return true;
            }
        }
    }
    return false;
}

} // namespace daliMQTT::utils

#endif // DALIMQTT_DALINAMINGUTILS_HXX