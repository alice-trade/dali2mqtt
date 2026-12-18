// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "utils/NvsHandle.hxx"
#include <esp_event.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <unity.h>

static constexpr char TAG[] = "TestRunner";

void run_config_store_tests();
void run_system_services_and_ota_tests();
void run_dali_frame_and_encoding_tests();
void run_dali_codec_tests();
void run_dali_registry_and_engine_tests();
void run_dali_input_events_tests();
void run_mqtt_and_bridge_tests();
void run_mqtt_command_routing_tests();
void run_arena_allocator_tests();
void run_wifi_and_system_tests();
void run_http_stream_tests();

#if defined(CONFIG_ESP_GCOV_ENABLE)
extern "C" void esp_gcov_dump(void);
#endif

static void erase_namespace(const char* ns) {
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "Test namespace '%s' cleared.", ns);
    }
}

static void unity_test_task(void* pvParameters) {
    ESP_LOGI(TAG, "Starting Unity Tests in dedicated task...");
    vTaskDelay(pdMS_TO_TICKS(100));

    UNITY_BEGIN();

    run_config_store_tests();
    run_system_services_and_ota_tests();
    run_arena_allocator_tests();
    run_dali_codec_tests();
    run_dali_registry_and_engine_tests();
    run_dali_frame_and_encoding_tests();
    run_dali_input_events_tests();
    run_mqtt_and_bridge_tests();
    run_mqtt_command_routing_tests();
    run_wifi_and_system_tests();
    run_http_stream_tests();

    UNITY_END();

    ESP_LOGI(TAG, "All unit tests executed successfully.");

#if defined(CONFIG_ESP_GCOV_ENABLE)
    ESP_LOGI(TAG, "Triggering GCOV Coverage Data Dump...");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_gcov_dump();
#endif

    vTaskDelete(nullptr);
}

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "Initializing hardware environment for Unity tests...");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    erase_namespace(daliMQTT::NVS_CONFIG_NAMESPACE);
    erase_namespace(daliMQTT::NVS_DALI_NAMESPACE);
    erase_namespace(daliMQTT::NVS_NAMES_NAMESPACE);

    xTaskCreate(unity_test_task, "unity_task", 24576, nullptr, 5, nullptr);
}