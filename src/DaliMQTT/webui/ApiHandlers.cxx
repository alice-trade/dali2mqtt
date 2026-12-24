// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "webui/ApiHandlers.hxx"
#include "dali/DaliDeviceRegistry.hxx"
#include "mqtt/MqttBridge.hxx"
#include "mqtt/MqttClient.hxx"
#include "network/NetworkPlatform.hxx"
#include "system/ConfigJson.hxx"
#include "system/ConfigStore.hxx"
#include "system/OtaService.hxx"
#include "utils/DaliLongAddrConversions.hxx"
#include "utils/DaliNamingUtils.hxx"
#include "utils/JsonArenaAllocator.hxx"
#include "utils/NvsHandle.hxx"
#include "webui/ApiContext.hxx"
#include <ArduinoJson.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <esp_chip_info.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <mbedtls/base64.h>

namespace daliMQTT {

static constexpr char TAG[] = "WebApi";

void ApiHandlers::webRebootTaskRunner(void*) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

void ApiHandlers::webScanTaskRunner(void* arg) {
    auto* c = static_cast<ApiContext*>(arg);
    c->daliRegistry.scanBus();
    c->daliRegistry.refreshGroupAssignmentsFromBus();
    c->daliRegistry.endOperation();
    vTaskDelete(nullptr);
}

void ApiHandlers::webInitTaskRunner(void* arg) {
    auto* c = static_cast<ApiContext*>(arg);
    c->daliRegistry.commissionNewDevices();
    c->daliRegistry.refreshGroupAssignmentsFromBus();
    c->daliRegistry.endOperation();
    vTaskDelete(nullptr);
}

void ApiHandlers::webInputInitTaskRunner(void* arg) {
    auto* c = static_cast<ApiContext*>(arg);
    c->daliRegistry.commission24BitDevices();
    c->daliRegistry.refreshGroupAssignmentsFromBus();
    c->daliRegistry.endOperation();
    vTaskDelete(nullptr);
}

void ApiHandlers::webGroupRefreshTaskRunner(void* arg) {
    auto* c = static_cast<ApiContext*>(arg);
    c->daliRegistry.refreshGroupAssignmentsFromBus();
    c->daliRegistry.endOperation();
    vTaskDelete(nullptr);
}

static void sendJsonError(httpd_req_t* req, const char* httpStatus, const char* msg, const bool closeConn = false) {
    char errBuf[160];
    snprintf(errBuf, sizeof(errBuf), R"({"status":"error","message":"%s"})", msg ? msg : "Error");
    httpd_resp_set_status(req, httpStatus);
    httpd_resp_set_type(req, "application/json");
    if (closeConn) {
        httpd_resp_set_hdr(req, "Connection", "close");
    }
    httpd_resp_send(req, errBuf, HTTPD_RESP_USE_STRLEN);
}

static char* readRequestBodyToArena(httpd_req_t* req, ApiContext* ctx, const size_t maxLen,
                                    size_t* outReceived = nullptr) {
    if (req->content_len == 0 || req->content_len > maxLen) {
        sendJsonError(req, "400 Bad Request", "Payload too large or empty");
        return nullptr;
    }

    auto* buf = static_cast<char*>(ctx->arena.allocate(req->content_len + 1));
    if (!buf) {
        sendJsonError(req, "500 Internal Server Error", "Arena allocation failed");
        return nullptr;
    }

    size_t received = 0;
    while (received < req->content_len) {
        const int ret = httpd_req_recv(req, buf + received, req->content_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                httpd_resp_send_408(req);
            }
            return nullptr;
        }
        received += static_cast<size_t>(ret);
    }
    buf[received] = '\0';

    if (outReceived) {
        *outReceived = received;
    }
    return buf;
}

static bool readStackBody(httpd_req_t* req, char* buf, const size_t bufSize) {
    if (req->content_len == 0 || req->content_len >= bufSize) {
        sendJsonError(req, "400 Bad Request", "Invalid payload size");
        return false;
    }

    size_t received = 0;
    while (received < req->content_len) {
        const int ret = httpd_req_recv(req, buf + received, req->content_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                httpd_resp_send_408(req);
            }
            return false;
        }
        received += static_cast<size_t>(ret);
    }
    buf[received] = '\0';
    return true;
}

static esp_err_t sendUnauthorized(httpd_req_t* req, const char* msg = "Auth required") {
    sendJsonError(req, "401 Unauthorized", msg);
    return ESP_FAIL;
}

static esp_err_t checkAuth(httpd_req_t* req, const ApiContext* ctx) {
    char authHdr[160];
    if (httpd_req_get_hdr_value_str(req, "Authorization", authHdr, sizeof(authHdr)) != ESP_OK) {
        return sendUnauthorized(req);
    }

    std::string_view authSv(authHdr);
    if (!authSv.starts_with("Basic ")) {
        return sendUnauthorized(req, "Malformed Authorization header");
    }
    authSv.remove_prefix(6);

    unsigned char decoded[128]{0};
    size_t decodedLen = 0;
    if (mbedtls_base64_decode(decoded, sizeof(decoded) - 1, &decodedLen,
                              reinterpret_cast<const unsigned char*>(authSv.data()), authSv.length()) != 0) {
        return sendUnauthorized(req, "Invalid Base64 credentials");
    }

    decoded[decodedLen] = '\0';
    std::string_view creds(reinterpret_cast<char*>(decoded));
    const size_t colonPos = creds.find(':');
    if (colonPos == std::string_view::npos) {
        return sendUnauthorized(req, "Malformed credentials");
    }

    const auto cfg = ctx->config.get();
    if (creds.substr(0, colonPos) == cfg->httpUser.c_str() && creds.substr(colonPos + 1) == cfg->httpPass.c_str()) {
        return ESP_OK;
    }

    return sendUnauthorized(req, "Invalid credentials");
}

esp_err_t ApiHandlers::getConfig(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    memory::JsonArenaAllocator allocator(ctx->arena);
    JsonDocument doc(&allocator);
    const auto cfg = ctx->config.get();
    ConfigJson::serialize(*cfg, doc, true);

    const size_t neededSize = measureJson(doc) + 1;
    auto* buf = static_cast<char*>(ctx->arena.allocate(neededSize));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Arena out of memory");
        return ESP_FAIL;
    }

    serializeJson(doc, buf, neededSize);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::setConfig(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    size_t received = 0;
    auto* buf = readRequestBodyToArena(req, ctx, 4096, &received);
    if (!buf) {
        return ESP_FAIL;
    }

    memory::JsonArenaAllocator allocator(ctx->arena);
    JsonDocument doc(&allocator);
    if (deserializeJson(doc, buf, received) != DeserializationError::Ok) {
        sendJsonError(req, "400 Bad Request", "Invalid JSON");
        return ESP_FAIL;
    }

    auto newCfg = *ctx->config.get();
    auto result = ConfigJson::apply(doc, newCfg);

    if (!result.success) {
        char msgBuf[96];
        snprintf(msgBuf, sizeof(msgBuf), "Field '%s' exceeds maximum length",
                 (result.errorMessage && result.errorMessage[0] != '\0') ? result.errorMessage : "value");
        sendJsonError(req, "400 Bad Request", msgBuf);
        return ESP_FAIL;
    }

    if (result.hassDiscoveryToggled) {
        result.requiresReboot = true;
    }

    const esp_err_t saveErr = ctx->config.save(newCfg);
    if (saveErr != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save configuration: %s", esp_err_to_name(saveErr));
        sendJsonError(req, "500 Internal Server Error", "Failed to save configuration");
        return ESP_FAIL;
    }
    ctx->daliRegistry.setPollIntervalMs(newCfg.daliPollIntervalMs);

    httpd_resp_set_type(req, "application/json");
    if (result.requiresReboot) {
        httpd_resp_send(req, R"({"status":"ok","reboot":true,"message":"Settings saved. Restarting device..."})",
                        HTTPD_RESP_USE_STRLEN);
        xTaskCreate(webRebootTaskRunner, "web_reboot", 2048, nullptr, 5, nullptr);
    } else {
        httpd_resp_send(req, R"({"status":"ok","reboot":false,"message":"Settings saved successfully."})",
                        HTTPD_RESP_USE_STRLEN);
    }
    return ESP_OK;
}

esp_err_t ApiHandlers::getInfo(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    esp_chip_info_t chipInfo{};
    esp_chip_info(&chipInfo);

    size_t gearsCount = 0;
    size_t inputsCount = 0;
    size_t faultCount = 0;
    size_t offlineCount = 0;
    const size_t devCount = ctx->daliRegistry.getDeviceCount();
    for (size_t i = 0; i < devCount; ++i) {
        const auto devOpt = ctx->daliRegistry.getDeviceAt(i);
        if (!devOpt)
            break;
        const auto& dev = *devOpt;
        const auto& id = getIdentity(dev);
        if (!id.available) {
            ++offlineCount;
        }
        if (const auto* gear = etl::get_if<ControlGear>(&dev)) {
            ++gearsCount;
            if (id.available && (gear->statusByte & 0x02) != 0) {
                ++faultCount;
            }
        } else {
            ++inputsCount;
        }
    }

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    memory::JsonArenaAllocator allocator(ctx->arena);
    JsonDocument doc(&allocator);

    doc["version"] = DALIMQTT_VERSION;
    doc["chip_model"] = (chipInfo.model == CHIP_ESP32C6)   ? "ESP32-C6"
                        : (chipInfo.model == CHIP_ESP32S3) ? "ESP32-S3"
                        : (chipInfo.model == CHIP_ESP32S2) ? "ESP32-S2"
                        : (chipInfo.model == CHIP_ESP32P4) ? "ESP32-P4"
                        : (chipInfo.model == CHIP_ESP32C5) ? "ESP32-C5"
                        : (chipInfo.model == CHIP_ESP32)   ? "ESP32"
                                                           : "?";
    doc["chip_cores"] = chipInfo.cores;
    doc["firmware_verbosity_level"] = CONFIG_LOG_DEFAULT_LEVEL;
    doc["free_heap"] = esp_get_free_heap_size();
    doc["uptime_seconds"] = static_cast<double>(esp_timer_get_time() / 1'000'000);
    doc["ip"] = ctx->network.getIpAddress().c_str();
    doc["network_type"] = NetworkPlatform::getInterfaceName();
    doc["mqtt_status"] = ctx->mqttClient.isConnected() ? "Connected" : "Disconnected";
    doc["net_status"] = ctx->network.isConnected() ? "Connected" : "Disconnected";
    const auto daliOp = ctx->daliRegistry.getOperationStatus();
    doc["dali_status"] = (daliOp == DaliOperationStatus::Idle)           ? "Idle"
                         : (daliOp == DaliOperationStatus::Scanning)     ? "Scanning"
                         : (daliOp == DaliOperationStatus::Initializing) ? "Initializing"
                                                                         : "Busy";
    doc["bus_health"] = (ctx->daliRegistry.checkBusHealth() == BusHealth::ShortCircuit) ? "short_circuit" : "ok";
    const auto busStats = ctx->daliRegistry.getBusStats();
    const auto busStatsObj = doc["bus_stats"].to<JsonObject>();
    busStatsObj["tx_frames"] = busStats.txFrames;
    busStatsObj["rx_frames"] = busStats.rxFrames;
    busStatsObj["collisions"] = busStats.collisions;
    busStatsObj["noise_corrupted"] = busStats.noiseCorrupted;
    busStatsObj["timeouts"] = busStats.timeouts;
    busStatsObj["tx_retries"] = busStats.txRetries;
    doc["gears_count"] = gearsCount;
    doc["inputs_count"] = inputsCount;
    doc["fault_count"] = faultCount;
    doc["offline_count"] = offlineCount;
    doc["configured"] = ctx->config.isConfigured();

    const auto ota = ctx->ota.getSnapshot();
    const auto otaObj = doc["ota"].to<JsonObject>();
    otaObj["installed_version"] = DALIMQTT_VERSION;
    otaObj["running_partition"] = ota.runningPartition.c_str();
    otaObj["pending_verify"] = ota.pendingVerify;
    otaObj["is_updating"] = (ota.status == OtaStatus::InProgress);
    otaObj["percentage"] = ota.percentage;
    otaObj["status"] = (ota.status == OtaStatus::InProgress) ? "in_progress"
                       : (ota.status == OtaStatus::Success)  ? "success"
                       : (ota.status == OtaStatus::Failed)   ? "failed"
                                                             : "idle";
    if (ota.status == OtaStatus::Failed && !ota.lastError.empty()) {
        otaObj["last_error"] = ota.lastError.c_str();
    }

    const size_t neededSize = measureJson(doc) + 1;
    auto* buf = static_cast<char*>(ctx->arena.allocate(neededSize));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Arena out of memory");
        return ESP_FAIL;
    }

    serializeJson(doc, buf, neededSize);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::rebootSystem(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (ctx->ota.isUpdating()) {
        sendJsonError(req, "409 Conflict", "OTA update in progress");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, R"({"status":"ok","reboot":true,"message":"Rebooting device..."})", HTTPD_RESP_USE_STRLEN);

    if (xTaskCreate(webRebootTaskRunner, "web_reboot", 2048, nullptr, 5, nullptr) != pdPASS) {
        esp_restart();
    }
    return ESP_OK;
}

esp_err_t ApiHandlers::getDaliDevices(httpd_req_t* req) {
    const auto* ctx = static_cast<const ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    const size_t devCount = ctx->daliRegistry.getDeviceCount();

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    httpd_resp_set_type(req, "application/json");
    HttpChunkStream stream{.req = req};

    stream.write(reinterpret_cast<const uint8_t*>("["), 1);
    bool first = true;

    for (size_t i = 0; i < devCount; ++i) {
        const auto devOpt = ctx->daliRegistry.getDeviceAt(i);
        if (!devOpt)
            break;
        const auto& dev = *devOpt;
        ctx->arena.reset();
        memory::JsonArenaAllocator allocator(ctx->arena);
        JsonDocument itemDoc(&allocator);

        const auto& id = getIdentity(dev);
        const auto addrStr = utils::longAddressToString(id.longAddress);

        itemDoc["long_address"] = addrStr.data();
        itemDoc["driverId"] = id.internalAddress.bus();
        itemDoc["short_address"] = id.internalAddress.shortAddr();
        itemDoc["available"] = id.available;
        if (!id.gtin.empty())
            itemDoc["gtin"] = id.gtin.c_str();

        if (const auto* gear = etl::get_if<ControlGear>(&dev)) {
            itemDoc["type"] = "gear";
            itemDoc["level"] = gear->currentLevel;
            if (gear->deviceType.has_value()) {
                itemDoc["dt"] = *gear->deviceType;
            }
            itemDoc["lamp_failure"] = (gear->statusByte & 0x02) != 0;
            itemDoc["min"] = gear->minLevel;
            itemDoc["max"] = gear->maxLevel;
            itemDoc["on_level"] = gear->powerOnLevel;
            itemDoc["fail_level"] = gear->systemFailureLevel;
            if (gear->color.has_value()) {
                itemDoc["supports_tc"] = gear->color->supportsTc;
                itemDoc["supports_rgb"] = gear->color->supportsRgb;
            }
        } else {
            itemDoc["type"] = "input";
        }

        if (!first) {
            stream.write(reinterpret_cast<const uint8_t*>(","), 1);
        }
        first = false;

        serializeJson(itemDoc, stream);
    }

    stream.write(reinterpret_cast<const uint8_t*>("]"), 1);
    stream.flush();

    httpd_resp_send_chunk(req, nullptr, 0);
    return ESP_OK;
}

esp_err_t ApiHandlers::controlDaliDevice(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    char body[128];
    if (!readStackBody(req, body, sizeof(body)))
        return ESP_FAIL;

    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok || !doc["address"].is<const char*>()) {
        sendJsonError(req, "400 Bad Request", "Invalid arguments");
        return ESP_FAIL;
    }

    auto laOpt = utils::stringToLongAddress(doc["address"].as<const char*>());
    if (!laOpt) {
        sendJsonError(req, "400 Bad Request", "Invalid address");
        return ESP_FAIL;
    }

    esp_err_t err = ESP_ERR_INVALID_ARG;
    uint8_t appliedLevel = 0;
    if (doc["level"].is<int>()) {
        appliedLevel = static_cast<uint8_t>(std::clamp(doc["level"].as<int>(), 0, 254));
        err = ctx->daliRegistry.setBrightness(*laOpt, appliedLevel);
    } else if (doc["state"].is<const char*>()) {
        const char* stateStr = doc["state"].as<const char*>();
        if (strcmp(stateStr, "ON") == 0) {
            err = ctx->daliRegistry.setPower(*laOpt, true);
            if (err == ESP_OK) {
                appliedLevel = ctx->daliRegistry.getLastLevel(*laOpt).value_or(254);
            }
        } else if (strcmp(stateStr, "OFF") == 0) {
            err = ctx->daliRegistry.setPower(*laOpt, false);
            appliedLevel = 0;
        } else {
            sendJsonError(req, "400 Bad Request", "Invalid state value");
            return ESP_FAIL;
        }
    } else {
        sendJsonError(req, "400 Bad Request", "Missing level or state");
        return ESP_FAIL;
    }

    if (err == ESP_ERR_NOT_FOUND) {
        sendJsonError(req, "404 Not Found", "Device not found");
        return ESP_FAIL;
    }
    if (err != ESP_OK) {
        sendJsonError(req, "500 Internal Server Error", "DALI command failed");
        return ESP_FAIL;
    }

    char respBuf[64];
    snprintf(respBuf, sizeof(respBuf), R"({"status":"ok","level":%u})", static_cast<unsigned>(appliedLevel));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, respBuf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::removeDaliDevice(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (ctx->ota.isUpdating()) {
        sendJsonError(req, "409 Conflict", "OTA update in progress", true);
        return ESP_FAIL;
    }

    char body[96];
    if (!readStackBody(req, body, sizeof(body)))
        return ESP_FAIL;

    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok) {
        sendJsonError(req, "400 Bad Request", "Invalid JSON");
        return ESP_OK;
    }

    const char* rawAddr = doc["address"].is<const char*>()        ? doc["address"].as<const char*>()
                          : doc["long_address"].is<const char*>() ? doc["long_address"].as<const char*>()
                                                                  : nullptr;
    if (!rawAddr) {
        sendJsonError(req, "400 Bad Request", "Missing address");
        return ESP_OK;
    }

    const auto laOpt = utils::stringToLongAddress(rawAddr);
    if (!laOpt) {
        sendJsonError(req, "400 Bad Request", "Invalid address");
        return ESP_OK;
    }

    DaliInternalAddr removedAddr{};
    bool isInput = false;
    const esp_err_t err = ctx->daliRegistry.removeDevice(*laOpt, &removedAddr, &isInput);
    if (err == ESP_ERR_INVALID_STATE) {
        sendJsonError(req, "409 Conflict", "Bus operation in progress");
        return ESP_OK;
    }
    if (err == ESP_ERR_NOT_FOUND) {
        sendJsonError(req, "404 Not Found", "Device not found");
        return ESP_OK;
    }
    if (err != ESP_OK) {
        sendJsonError(req, "500 Internal Server Error", "Failed to remove device");
        return ESP_OK;
    }

    if (!isInput) {
        MqttBridge::clearRetainedDeviceTopics(ctx->mqttClient, *ctx->config.get(), *laOpt, removedAddr.bus());
    }

    const auto addrStr = utils::longAddressToString(*laOpt);
    char respBuf[64];
    snprintf(respBuf, sizeof(respBuf), R"({"status":"ok","address":"%s"})", addrStr.data());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, respBuf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::scanDaliBus(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (!ctx->daliRegistry.tryBeginOperation(DaliOperationStatus::Scanning)) {
        sendJsonError(req, "409 Conflict", "Operation in progress");
        return ESP_OK;
    }

    const BaseType_t ret = xTaskCreate(webScanTaskRunner, "web_scan", 4096, ctx, 4, nullptr);
    if (ret != pdPASS) {
        ctx->daliRegistry.endOperation();
        sendJsonError(req, "500 Internal Server Error", "Task creation failed");
        return ESP_FAIL;
    }

    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok","message":"Scan initiated"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::initializeDaliBus(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (!ctx->daliRegistry.tryBeginOperation(DaliOperationStatus::Initializing)) {
        sendJsonError(req, "409 Conflict", "Operation in progress");
        return ESP_OK;
    }

    const BaseType_t ret = xTaskCreate(webInitTaskRunner, "web_init", 4096, ctx, 4, nullptr);
    if (ret != pdPASS) {
        ctx->daliRegistry.endOperation();
        sendJsonError(req, "500 Internal Server Error", "Task creation failed");
        return ESP_FAIL;
    }

    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok","message":"Commissioning initiated"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::initializeDaliInputs(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (!ctx->daliRegistry.tryBeginOperation(DaliOperationStatus::Initializing)) {
        sendJsonError(req, "409 Conflict", "Operation in progress");
        return ESP_OK;
    }

    const BaseType_t ret = xTaskCreate(webInputInitTaskRunner, "web_inp_init", 4096, ctx, 4, nullptr);
    if (ret != pdPASS) {
        ctx->daliRegistry.endOperation();
        sendJsonError(req, "500 Internal Server Error", "Task creation failed");
        return ESP_FAIL;
    }

    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok","message":"Input device commissioning initiated"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::getDaliStatus(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    auto s = "idle";
    switch (ctx->daliRegistry.getOperationStatus()) {
    case DaliOperationStatus::Scanning:
        s = "scanning";
        break;
    case DaliOperationStatus::Initializing:
        s = "initializing";
        break;
    case DaliOperationStatus::RefreshingGroups:
        s = "refreshing_groups";
        break;
    default:
        break;
    }

    char buf[64];
    snprintf(buf, sizeof(buf), R"({"status":"%s"})", s);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::getDaliNames(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    auto* buf = static_cast<char*>(ctx->arena.allocate(utils::MAX_NAMES_JSON_SIZE));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Arena out of memory");
        return ESP_FAIL;
    }

    strncpy(buf, "{}", utils::MAX_NAMES_JSON_SIZE);
    const NvsHandle nvs(NVS_NAMES_NAMESPACE, NVS_READONLY);
    if (nvs) {
        size_t len = utils::MAX_NAMES_JSON_SIZE;
        nvs_get_str(nvs.get(), "names_json", buf, &len);
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::setDaliNames(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK) {
        return ESP_FAIL;
    }

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    size_t received = 0;
    auto* buf = readRequestBodyToArena(req, ctx, utils::MAX_NAMES_JSON_SIZE - 1, &received);
    if (!buf) {
        return ESP_FAIL;
    }

    memory::JsonArenaAllocator allocator(ctx->arena);
    JsonDocument filter(&allocator);
    filter.to<JsonObject>();
    JsonDocument doc(&allocator);

    const DeserializationError jsonErr =
        deserializeJson(doc, static_cast<const char*>(buf), received, DeserializationOption::Filter(filter));
    if (jsonErr != DeserializationError::Ok || !doc.is<JsonObject>()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON object");
        return ESP_FAIL;
    }

    const NvsHandle nvs(NVS_NAMES_NAMESPACE, NVS_READWRITE);
    if (!nvs) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS open failed");
        return ESP_FAIL;
    }

    esp_err_t err = nvs_set_str(nvs.get(), "names_json", buf);
    if (err == ESP_OK) {
        err = nvs_commit(nvs.get());
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to commit names to NVS: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS commit failed");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok","message":"Names saved successfully"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::getDaliGroups(httpd_req_t* req) {
    const auto* ctx = static_cast<const ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    const auto assignments = ctx->daliRegistry.getGroupAssignments();

    httpd_resp_set_type(req, "application/json");
    HttpChunkStream stream{.req = req};

    stream.write('{');
    bool firstDevice = true;
    for (const auto& [longAddr, groups] : assignments) {
        if (!firstDevice) {
            stream.write(',');
        }
        firstDevice = false;

        const auto laStr = utils::longAddressToString(longAddr);
        char entryBuf[64];
        size_t pos = 0;
        int n = snprintf(entryBuf, sizeof(entryBuf), R"("%s":[)", laStr.data());
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(entryBuf))
            continue;
        pos = static_cast<size_t>(n);

        bool firstGroup = true;
        for (int i = 0; i < 16; ++i) {
            if (groups.test(i)) {
                n = snprintf(entryBuf + pos, sizeof(entryBuf) - pos, "%s%d", firstGroup ? "" : ",", i);
                if (n > 0 && static_cast<size_t>(n) < sizeof(entryBuf) - pos)
                    pos += static_cast<size_t>(n);
                firstGroup = false;
            }
        }
        if (pos < sizeof(entryBuf))
            entryBuf[pos++] = ']';
        stream.write(reinterpret_cast<const uint8_t*>(entryBuf), pos);
    }

    stream.write('}');
    stream.flush();
    httpd_resp_send_chunk(req, nullptr, 0);
    return ESP_OK;
}

esp_err_t ApiHandlers::setDaliGroups(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (ctx->daliRegistry.getOperationStatus() != DaliOperationStatus::Idle) {
        sendJsonError(req, "409 Conflict", "Bus operation in progress", true);
        return ESP_FAIL;
    }

    GroupAssignments requestedAssignments;
    {
        std::lock_guard<std::mutex> lock(ctx->arenaMutex);
        ctx->arena.reset();

        size_t received = 0;
        auto* buf = readRequestBodyToArena(req, ctx, 2048, &received);
        if (!buf) {
            return ESP_FAIL;
        }

        memory::JsonArenaAllocator allocator(ctx->arena);
        JsonDocument doc(&allocator);
        if (deserializeJson(doc, buf, received) != DeserializationError::Ok || !doc.is<JsonObject>()) {
            sendJsonError(req, "400 Bad Request", "Invalid JSON object");
            return ESP_FAIL;
        }

        for (JsonPair kv : doc.as<JsonObject>()) {
            const auto laOpt = utils::stringToLongAddress(kv.key().c_str());
            if (!laOpt || !kv.value().is<JsonArray>())
                continue;

            GroupMask newMask;
            for (JsonVariant g : kv.value().as<JsonArray>()) {
                if (g.is<uint8_t>() && g.as<uint8_t>() < 16)
                    newMask.set(g.as<uint8_t>());
            }
            if (!requestedAssignments.full() || requestedAssignments.contains(*laOpt)) {
                requestedAssignments[*laOpt] = newMask;
            }
        }
    }

    const auto currentAssignments = ctx->daliRegistry.getGroupAssignments();
    for (const auto& [longAddr, newMask] : requestedAssignments) {
        GroupMask curMask;
        if (const auto it = currentAssignments.find(longAddr); it != currentAssignments.end()) {
            curMask = it->second;
        }

        for (uint8_t i = 0; i < 16; ++i) {
            if (newMask.test(i) != curMask.test(i)) {
                const esp_err_t err = ctx->daliRegistry.setDeviceGroupMembership(longAddr, i, newMask.test(i));
                if (err != ESP_OK) {
                    sendJsonError(req, (err == ESP_ERR_NOT_FOUND) ? "404 Not Found" : "500 Internal Server Error",
                                  "Failed to update group membership");
                    return ESP_FAIL;
                }
            }
        }
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::controlDaliGroup(httpd_req_t* req) {
    const auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    char body[128];
    if (!readStackBody(req, body, sizeof(body)))
        return ESP_FAIL;

    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok || !doc["group_id"].is<int>()) {
        sendJsonError(req, "400 Bad Request", "Invalid arguments");
        return ESP_FAIL;
    }

    const int rawGroup = doc["group_id"].as<int>();
    if (rawGroup < 0 || rawGroup >= 16) {
        sendJsonError(req, "400 Bad Request", "Invalid group id");
        return ESP_FAIL;
    }
    const uint8_t groupId = static_cast<uint8_t>(rawGroup);

    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (doc["level"].is<int>()) {
        const uint8_t lvl = static_cast<uint8_t>(std::clamp(doc["level"].as<int>(), 0, 254));
        err = ctx->daliRegistry.setGroupBrightness(0, groupId, lvl);
    } else if (doc["state"].is<const char*>()) {
        const char* stateStr = doc["state"].as<const char*>();
        if (strcmp(stateStr, "ON") == 0) {
            err = ctx->daliRegistry.setGroupPower(0, groupId, true);
        } else if (strcmp(stateStr, "OFF") == 0) {
            err = ctx->daliRegistry.setGroupPower(0, groupId, false);
        } else {
            sendJsonError(req, "400 Bad Request", "Invalid state value");
            return ESP_FAIL;
        }
    } else {
        sendJsonError(req, "400 Bad Request", "Missing level or state");
        return ESP_FAIL;
    }

    if (err != ESP_OK) {
        sendJsonError(req, "500 Internal Server Error", "DALI group command failed");
        return ESP_FAIL;
    }

    const uint8_t currentLevel = ctx->daliRegistry.getGroupState(0, groupId).currentLevel;
    char respBuf[64];
    snprintf(respBuf, sizeof(respBuf), R"({"status":"ok","level":%u})", static_cast<unsigned>(currentLevel));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, respBuf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::refreshDaliGroups(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (!ctx->daliRegistry.tryBeginOperation(DaliOperationStatus::RefreshingGroups)) {
        sendJsonError(req, "409 Conflict", "Operation in progress");
        return ESP_OK;
    }

    if (xTaskCreate(webGroupRefreshTaskRunner, "web_grp", 4096, ctx, 4, nullptr) != pdPASS) {
        ctx->daliRegistry.endOperation();
        sendJsonError(req, "500 Internal Server Error", "Task creation failed");
        return ESP_FAIL;
    }

    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::getDaliScenes(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (ctx->daliRegistry.getOperationStatus() != DaliOperationStatus::Idle) {
        sendJsonError(req, "409 Conflict", "Bus operation in progress");
        return ESP_OK;
    }

    char queryBuf[32];
    uint8_t sceneId = 0;
    if (httpd_req_get_url_query_str(req, queryBuf, sizeof(queryBuf)) == ESP_OK) {
        char param[8];
        if (httpd_query_key_value(queryBuf, "id", param, sizeof(param)) == ESP_OK) {
            uint8_t parsedId = 0;
            const size_t paramLen = strlen(param);
            const auto [ptr, ec] = std::from_chars(param, param + paramLen, parsedId);
            if (ec != std::errc{} || ptr != param + paramLen || parsedId >= 16) {
                sendJsonError(req, "400 Bad Request", "Invalid scene id");
                return ESP_FAIL;
            }
            sceneId = parsedId;
        }
    }

    const auto levels = ctx->daliRegistry.querySceneLevels(0, sceneId);

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    memory::JsonArenaAllocator allocator(ctx->arena);
    JsonDocument doc(&allocator);
    doc["scene_id"] = sceneId;
    auto lObj = doc["levels"].to<JsonObject>();

    for (uint8_t sa = 0; sa < 64; ++sa) {
        if (levels[sa] != 255) {
            auto laOpt = ctx->daliRegistry.getLongAddress(DaliInternalAddr(0, sa));
            if (laOpt)
                lObj[utils::longAddressToString(*laOpt).data()] = levels[sa];
        }
    }

    const size_t neededSize = measureJson(doc) + 1;
    auto* buf = static_cast<char*>(ctx->arena.allocate(neededSize));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Arena out of memory");
        return ESP_FAIL;
    }

    serializeJson(doc, buf, neededSize);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::setDaliScenes(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK)
        return ESP_FAIL;

    if (ctx->daliRegistry.getOperationStatus() != DaliOperationStatus::Idle) {
        sendJsonError(req, "409 Conflict", "Bus operation in progress", true);
        return ESP_FAIL;
    }

    uint8_t sceneId = 0;
    SceneLevels levels{};
    levels.fill(255);
    {
        std::lock_guard<std::mutex> lock(ctx->arenaMutex);
        ctx->arena.reset();

        size_t received = 0;
        auto* buf = readRequestBodyToArena(req, ctx, 2048, &received);
        if (!buf) {
            return ESP_FAIL;
        }

        memory::JsonArenaAllocator allocator(ctx->arena);
        JsonDocument doc(&allocator);
        if (deserializeJson(doc, buf, received) != DeserializationError::Ok || !doc["scene_id"].is<int>() ||
            !doc["levels"].is<JsonObject>()) {
            sendJsonError(req, "400 Bad Request", "Invalid scene payload");
            return ESP_FAIL;
        }

        const int rawSceneId = doc["scene_id"].as<int>();
        if (rawSceneId < 0 || rawSceneId >= 16) {
            sendJsonError(req, "400 Bad Request", "Invalid scene id");
            return ESP_FAIL;
        }
        sceneId = static_cast<uint8_t>(rawSceneId);

        for (JsonPair kv : doc["levels"].as<JsonObject>()) {
            const auto laOpt = utils::stringToLongAddress(kv.key().c_str());
            if (!laOpt || !kv.value().is<int>())
                continue;
            const auto intAddr = ctx->daliRegistry.getInternalAddress(*laOpt);
            if (intAddr && intAddr->isAssigned()) {
                const int rawLvl = kv.value().as<int>();
                levels[intAddr->shortAddr()] = (rawLvl >= 255) ? 255 : static_cast<uint8_t>(std::clamp(rawLvl, 0, 254));
            }
        }
    }

    if (ctx->daliRegistry.saveSceneLevels(0, sceneId, levels) != ESP_OK) {
        sendJsonError(req, "500 Internal Server Error", "Failed to save scene");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, R"({"status":"ok"})", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t ApiHandlers::uploadOtaFirmware(httpd_req_t* req) {
    auto* ctx = static_cast<ApiContext*>(req->user_ctx);
    if (checkAuth(req, ctx) != ESP_OK) {
        return ESP_FAIL;
    }

    if (req->content_len == 0) {
        sendJsonError(req, "400 Bad Request", "Empty firmware payload", true);
        return ESP_FAIL;
    }

    char shaHdr[72]{};
    const size_t shaLen = httpd_req_get_hdr_value_len(req, "X-Firmware-SHA256");
    if (shaLen > 0) {
        if (shaLen >= sizeof(shaHdr) ||
            httpd_req_get_hdr_value_str(req, "X-Firmware-SHA256", shaHdr, sizeof(shaHdr)) != ESP_OK) {
            sendJsonError(req, "400 Bad Request", "Invalid X-Firmware-SHA256 header", true);
            return ESP_FAIL;
        }
    }

    std::lock_guard<std::mutex> lock(ctx->arenaMutex);
    ctx->arena.reset();

    constexpr size_t CHUNK_SIZE = 4096;
    auto* chunkBuf = static_cast<uint8_t*>(ctx->arena.allocate(CHUNK_SIZE));
    if (!chunkBuf) {
        sendJsonError(req, "500 Internal Server Error", "Arena out of memory", true);
        return ESP_FAIL;
    }

    const esp_err_t beginErr = ctx->ota.beginSession(req->content_len, std::string_view(shaHdr, shaLen));
    if (beginErr == ESP_ERR_INVALID_STATE) {
        sendJsonError(req, "409 Conflict", "OTA update already in progress", true);
        return ESP_FAIL;
    }
    if (beginErr == ESP_ERR_INVALID_SIZE) {
        sendJsonError(req, "413 Payload Too Large", "Firmware exceeds OTA partition size", true);
        return ESP_FAIL;
    }
    if (beginErr == ESP_ERR_INVALID_ARG) {
        const auto snap = ctx->ota.getSnapshot();
        sendJsonError(req, "400 Bad Request",
                      snap.lastError.empty() ? "Invalid firmware request" : snap.lastError.c_str(), true);
        return ESP_FAIL;
    }
    if (beginErr != ESP_OK) {
        const auto snap = ctx->ota.getSnapshot();
        sendJsonError(req, "500 Internal Server Error",
                      snap.lastError.empty() ? "Failed to initialize OTA" : snap.lastError.c_str(), true);
        return ESP_FAIL;
    }

    OtaSessionGuard sessionGuard(ctx->ota);
    size_t received = 0;
    int timeoutRetries = 0;

    while (received < req->content_len) {
        const size_t toRead = std::min<size_t>(CHUNK_SIZE, req->content_len - received);
        const int ret = httpd_req_recv(req, reinterpret_cast<char*>(chunkBuf), toRead);
        if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeoutRetries <= 3) {
                continue;
            }
            ctx->ota.abortSession("HTTP upload timed out");
            sessionGuard.dismiss();
            httpd_resp_send_408(req);
            return ESP_FAIL;
        }
        timeoutRetries = 0;

        if (ret <= 0) {
            return ESP_FAIL;
        }

        const esp_err_t writeErr = ctx->ota.writeChunk(chunkBuf, static_cast<size_t>(ret));
        if (writeErr != ESP_OK) {
            sessionGuard.dismiss();
            const auto snap = ctx->ota.getSnapshot();
            sendJsonError(req, "400 Bad Request",
                          snap.lastError.empty() ? "Firmware write failed" : snap.lastError.c_str(), true);
            return ESP_FAIL;
        }
        received += static_cast<size_t>(ret);
        vTaskDelay(1);
    }

    sessionGuard.dismiss();
    const esp_err_t finishErr = ctx->ota.finishSession(/*rebootAfterSuccess=*/false);
    if (finishErr != ESP_OK) {
        const auto snap = ctx->ota.getSnapshot();
        sendJsonError(req, "400 Bad Request",
                      snap.lastError.empty() ? "Firmware verification failed" : snap.lastError.c_str(), true);
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, R"({"status":"ok","reboot":true,"message":"Firmware uploaded. Rebooting..."})",
                    HTTPD_RESP_USE_STRLEN);
    ctx->ota.scheduleReboot(1500);
    return ESP_OK;
}

} // namespace daliMQTT