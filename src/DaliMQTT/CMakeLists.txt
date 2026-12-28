# Copyright (c) 2025-2026 Alice-Trade Inc.
# SPDX-License-Identifier: GPL-3.0-or-later

# DaliMQTT-Core Build Script
# All required variables should be set up up to this file
add_library(DaliMQTT-Core STATIC)

target_compile_options(DaliMQTT-Core PRIVATE
        -Wall
        -Wextra
        -Wshadow
        -Wdouble-promotion
        -Wimplicit-fallthrough
        -Wmissing-declarations
        -Wunused
        -Wformat=2
        -Wno-missing-field-initializers
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/pch.hxx")
    target_precompile_headers(DaliMQTT-Core PRIVATE pch.hxx)
endif()

set(_HAS_SOURCE_DATE_EPOCH FALSE)
if(DEFINED ENV{SOURCE_DATE_EPOCH} AND NOT "$ENV{SOURCE_DATE_EPOCH}" STREQUAL "")
    if(NOT "$ENV{SOURCE_DATE_EPOCH}" MATCHES "^[0-9]+$")
        message(FATAL_ERROR "SOURCE_DATE_EPOCH must be a non-negative Unix timestamp, got: '$ENV{SOURCE_DATE_EPOCH}'")
    endif()
    set(_HAS_SOURCE_DATE_EPOCH TRUE)
endif()

set(PROJ_BUILD_TIMESTAMP "")
if(NOT CONFIG_APP_REPRODUCIBLE_BUILD OR _HAS_SOURCE_DATE_EPOCH)
    string(TIMESTAMP PROJ_BUILD_TIMESTAMP "%Y-%m-%dT%H:%M:%SZ" UTC)
endif()

set(PROJ_ASSET_ETAG "${PROJVER}")
if(NOT PROJ_BUILD_TIMESTAMP STREQUAL "")
    if(NOT PROJVER STREQUAL "")
        set(PROJ_ASSET_ETAG "${PROJVER}-${PROJ_BUILD_TIMESTAMP}")
    else()
        set(PROJ_ASSET_ETAG "${PROJ_BUILD_TIMESTAMP}")
    endif()
endif()

configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/system/BuildInfo.hxx.in"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/system/BuildInfo.hxx"
        @ONLY
)

# Target definitions
target_compile_definitions(DaliMQTT-Core PRIVATE
        $<$<CONFIG:Debug>:_DEBUG_DALIMQTT_>
        DALIMQTT_VERSION=\"${PROJVER}\"
)

target_compile_options(DaliMQTT-Core PRIVATE
        ${_idf_compile_options}
        $<$<COMPILE_LANGUAGE:C>:${_idf_c_compile_options}>
        $<$<COMPILE_LANGUAGE:CXX>:${_idf_cxx_compile_options}>
)

target_include_directories(DaliMQTT-Core PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

target_include_directories(DaliMQTT-Core PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

target_sources(DaliMQTT-Core PRIVATE
                utils/DaliLongAddrConversions.hxx
                utils/NvsHandle.hxx
                utils/DaliNamingUtils.hxx
                utils/DaliSensorMath.hxx
                utils/Arena.hxx
                utils/JsonArenaAllocator.hxx
)

add_subdirectory(system)
add_subdirectory(dali)
add_subdirectory(mqtt)
add_subdirectory(webui)
add_subdirectory(network)


target_link_libraries(DaliMQTT-Core PUBLIC
        idf::nvs_flash
        idf::log
        idf::esp_event
        ArduinoJson
        etl::etl
        idf::esp_ringbuf
        idf::esp_driver_gpio
        idf::esp_driver_rmt
        idf::esp_netif
        idf::freertos
        idf::esp_timer
        idf::esp-mqtt-src
        idf::mdns
        idf::cxx
        idf::esp_http_client
        idf::mbedtls
        idf::app_update
)