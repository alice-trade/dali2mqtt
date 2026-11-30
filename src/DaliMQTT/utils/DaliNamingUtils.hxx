// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_DALINAMINGUTILS_HXX
#define DALIMQTT_DALINAMINGUTILS_HXX

#include "utils/NvsHandle.hxx"
#include <ArduinoJson.h>
#include <memory>
#include <new>
#include <string>

namespace daliMQTT::utils {

inline bool loadDeviceNames(JsonDocument& outDoc) {
    NvsHandle nvs("dali_names", NVS_READONLY);
    if (!nvs)
        return false;

    size_t reqSize = 0;
    if (nvs_get_str(nvs.get(), "names_json", nullptr, &reqSize) != ESP_OK || reqSize <= 2) {
        return false;
    }

    std::unique_ptr<char[]> buf(new (std::nothrow) char[reqSize]);
    if (!buf || nvs_get_str(nvs.get(), "names_json", buf.get(), &reqSize) != ESP_OK) {
        return false;
    }

    return deserializeJson(outDoc, static_cast<const char*>(buf.get())) == DeserializationError::Ok &&
           outDoc.is<JsonObject>();
}

inline std::string getDeviceCustomName(const char* longAddrStr) {
    JsonDocument doc;
    if (loadDeviceNames(doc)) {
        if (doc[longAddrStr].is<const char*>()) {
            return doc[longAddrStr].as<const char*>();
        }
    }
    return "";
}

} // namespace daliMQTT::utils

#endif // DALIMQTT_DALINAMINGUTILS_HXX