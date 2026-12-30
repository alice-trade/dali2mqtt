target_sources(DaliMQTT-Core PRIVATE
        NetworkPlatform.hxx
        NetworkPlatform.icc
)

if(CONFIG_DALI2MQTT_NET_ETHERNET)
    message(STATUS "Network: Compiling Ethernet Backend (W5500/EMAC)")
    target_sources(DaliMQTT-Core PRIVATE EthernetBackend.cxx EthernetBackend.hxx EthernetBackend.icc)
    target_link_libraries(DaliMQTT-Core PUBLIC idf::esp_eth)
    if(TARGET idf::esp_driver_spi)
        target_link_libraries(DaliMQTT-Core PUBLIC idf::esp_driver_spi)
    endif()
    if(TARGET idf::w5500)
        target_link_libraries(DaliMQTT-Core PUBLIC idf::w5500)
    endif()
    if(TARGET idf::lan87xx)
        target_link_libraries(DaliMQTT-Core PUBLIC idf::lan87xx)
    endif()
else()
    message(STATUS "Network: Compiling Wi-Fi Backend")
    target_sources(DaliMQTT-Core PRIVATE WifiBackend.cxx WifiBackend.hxx WifiBackend.icc)
    target_link_libraries(DaliMQTT-Core PUBLIC idf::esp_wifi)
endif()