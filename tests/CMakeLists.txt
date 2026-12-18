cmake_minimum_required(VERSION 3.22)
project(DaliMQTTTestFirmware LANGUAGES C CXX)

include(${PROJDIR}/scripts/common.cmake)
include(${PROJDIR}/scripts/idf_buildup.cmake)

add_subdirectory(${PROJDIR}/src/DaliMQTT MainSourceTree)
set(TEST_APP_NAME "${CMAKE_PROJECT_NAME}.elf")

add_executable(${TEST_APP_NAME}
        test_cases.cxx
)

target_sources(${TEST_APP_NAME} PRIVATE
        system/ConfigStore.test.cxx
        system/SystemServices.test.cxx
        dali/DaliFrame.test.cxx
        dali/RmtCodec.test.cxx
        dali/DaliRegistry.test.cxx
        dali/DaliInputEvents.test.cxx
        mqtt/MqttPublishSpy.cxx
        mqtt/MqttCommandRouting.test.cxx
        mqtt/MqttBridge.test.cxx
        utils/Arena.test.cxx
        wifi/WifiSystem.test.cxx
        webui/HttpStream.test.cxx
)
target_link_options(${TEST_APP_NAME} PRIVATE
        -Wl,--wrap=esp_mqtt_client_publish
)
target_link_libraries(${TEST_APP_NAME} PRIVATE
        DaliMQTT-Core
        idf::unity
        idf::esp_http_client
)

idf_build_executable(${TEST_APP_NAME})

target_compile_options(${TEST_APP_NAME} PRIVATE
        ${_idf_compile_options}
        $<$<COMPILE_LANGUAGE:C>:${_idf_c_compile_options}>
        $<$<COMPILE_LANGUAGE:CXX>:${_idf_cxx_compile_options}>
        -Wno-missing-field-initializers
)

if(CONFIG_ESP_GCOV_ENABLE AND ENABLE_COVERAGE)
    target_link_libraries(${TEST_APP_NAME} PRIVATE
            idf::esp_gcov
    )

    target_compile_options(DaliMQTT-Core PRIVATE
            --coverage
            -Og
    )

    target_link_options(${TEST_APP_NAME} PRIVATE
            --coverage
    )

    idf_create_coverage_report(${CMAKE_CURRENT_BINARY_DIR}/coverage_report)
    idf_clean_coverage_report(${CMAKE_CURRENT_BINARY_DIR}/coverage_report)
endif()