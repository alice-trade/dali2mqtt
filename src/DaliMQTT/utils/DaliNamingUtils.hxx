// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DALIMQTT_DALINAMINGUTILS_HXX
#define DALIMQTT_DALINAMINGUTILS_HXX

#include "utils/Arena.hxx"
#include "utils/JsonArenaAllocator.hxx"
#include "utils/NvsHandle.hxx"
#include <ArduinoJson.h>
#include <cstdio>

namespace daliMQTT::utils {

inline constexpr size_t MAX_NAMES_JSON_SIZE = 3072;

inline bool loadDeviceNames(JsonDocument& outDoc, memory::Arena& arena) {
    const NvsHandle nvs("dali_names", NVS_READONLY);
    if (!nvs)
        return false;

    size_t reqSize = 0;
    if (nvs_get_str(nvs.get(), "names_json", nullptr, &reqSize) != ESP_OK || reqSize <= 2 ||
        reqSize > MAX_NAMES_JSON_SIZE) {
        return false;
    }

    auto* buf = static_cast<char*>(arena.allocate(reqSize));
    if (!buf || nvs_get_str(nvs.get(), "names_json", buf, &reqSize) != ESP_OK) {
        return false;
    }

    return deserializeJson(outDoc, buf) == DeserializationError::Ok && outDoc.is<JsonObject>();
}

inline bool getDeviceCustomName(const char* longAddrStr, char* outName, const size_t outNameSize,
                                memory::Arena& arena) {
    if (!longAddrStr || !outName || outNameSize == 0)
        return false;

    outName[0] = '\0';
    arena.reset();

    memory::JsonArenaAllocator allocator(arena);
    JsonDocument doc(&allocator);
    if (loadDeviceNames(doc, arena)) {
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